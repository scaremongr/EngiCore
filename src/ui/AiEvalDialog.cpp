#include "AiEvalDialog.h"
#include "AiDialogTheme.h"
#include "AiHostBridge.h"
#include "AiImageViewerDialog.h"
#include "AiPrivacyShield.h"
#include "AiSettingsDialog.h"
#include "AiTranscriptRenderer.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cstdlib>
#include <memory>

namespace {

QString formatSignedDouble(double v, int decimals, const QString &suffix = QString())
{
    return QStringLiteral("%1%2%3")
        .arg(v >= 0.0 ? QStringLiteral("+") : QString())
        .arg(QString::number(v, 'f', decimals))
        .arg(suffix);
}

QString formatDurationSec(qint64 ms)
{
    return QStringLiteral("%1 с").arg(QString::number(ms / 1000.0, 'f', 1));
}

QStringList splitNonEmptyItems(const QString &raw)
{
    QStringList out;
    QString s = raw;
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    s.replace(QLatin1Char(','), QLatin1Char('\n'));
    s.replace(QLatin1Char(';'), QLatin1Char('\n'));
    for (const QString &part : s.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString trm = part.trimmed();
        if (!trm.isEmpty() && !out.contains(trm)) {
            out.append(trm);
        }
    }
    return out;
}

void configureCompactTable(QTableWidget *tbl, const QList<int> &widths, const QStringList &tooltips)
{
    if (!tbl) return;
    tbl->setWordWrap(false);
    tbl->setTextElideMode(Qt::ElideRight);
    tbl->setAlternatingRowColors(true);
    tbl->setSelectionBehavior(QAbstractItemView::SelectRows);
    tbl->setEditTriggers(QAbstractItemView::NoEditTriggers);

    tbl->verticalHeader()->setVisible(false);
    tbl->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    tbl->verticalHeader()->setDefaultSectionSize(26);
    tbl->verticalHeader()->setMinimumSectionSize(24);

    tbl->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    tbl->horizontalHeader()->setStretchLastSection(true);
    tbl->horizontalHeader()->setMinimumSectionSize(32);

    const int cols = tbl->columnCount();
    for (int c = 0; c < cols; ++c) {
        if (c < widths.size() && widths[c] > 0) {
            tbl->setColumnWidth(c, widths[c]);
        }
        if (QTableWidgetItem *hi = tbl->horizontalHeaderItem(c)) {
            if (c < tooltips.size() && !tooltips[c].isEmpty()) {
                hi->setToolTip(tooltips[c]);
            }
        }
    }
}

void appendHtmlAndScroll(QTextBrowser *view, const QString &html)
{
    if (!view || html.isEmpty()) return;
    AiTranscriptRenderer::appendCleanHtml(view->document(), html);
    if (QScrollBar *sb = view->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
}

/// Status colours of the light theme are hard to read on a dark page, so they are taken from the theme.
QString themed(QString html, bool dark)
{
    const AiDialogPalette pal = AiDialogTheme::palette(dark);
    return html.replace(QLatin1String("#dc2626"), pal.danger.name())
        .replace(QLatin1String("#d97706"), pal.warn.name())
        .replace(QLatin1String("#16a34a"), pal.success.name());
}

QString renderToolCardHtml(const AiEvalToolTrace &tr, bool dark, bool fullDetails)
{
    const QString friendly = AiTranscriptRenderer::friendlyToolName(tr.toolName);
    const QString bg = tr.ok
        ? (dark ? QStringLiteral("#102218") : QStringLiteral("#f0fdf4"))
        : (dark ? QStringLiteral("#2a1215") : QStringLiteral("#fef2f2"));
    const QString border = tr.ok
        ? (dark ? QStringLiteral("#1f6f43") : QStringLiteral("#86efac"))
        : (dark ? QStringLiteral("#8c2d38") : QStringLiteral("#fca5a5"));
    const QString badgeBg = tr.ok ? QStringLiteral("#15803d") : QStringLiteral("#dc2626");
    const QString badgeText = tr.ok ? QStringLiteral("OK") : QStringLiteral("ERR");
    const QString muted = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    const QString codeBg = dark ? QStringLiteral("#0d1117") : QStringLiteral("#f8fafc");
    const QString textColor = dark ? QStringLiteral("#e2e8f0") : QStringLiteral("#0f172a");

    const QString argsStr = QString::fromUtf8(
        QJsonDocument(tr.rawArgs).toJson(fullDetails ? QJsonDocument::Indented : QJsonDocument::Compact));
    const int argsMax = fullDetails ? 1800 : 280;
    const QString argsClipped = argsStr.size() > argsMax ? (argsStr.left(argsMax) + QStringLiteral("…")) : argsStr;

    const QString rawOutcome = tr.ok ? tr.resultSummary : tr.errorText;
    const int outMax = fullDetails ? 1200 : 240;
    const QString outClipped = rawOutcome.size() > outMax ? (rawOutcome.left(outMax) + QStringLiteral("…")) : rawOutcome;

    QString html = QStringLiteral(
        "<div style='margin:4px 0; padding:6px 10px; background:%1; border-left:3px solid %2; "
        "border-radius:6px; color:%3; font-size:9pt;'>"
        "<div style='margin-bottom:3px;'>"
        "<span style='background:%4; color:#ffffff; padding:1px 6px; border-radius:4px; "
        "font-size:8pt; font-weight:700;'>%5</span> "
        "<b>%6</b> <code style='color:%7;'>%8</code> "
        "<span style='color:%7; font-size:8pt;'>· Ход %9, шаг %10 · %11 мс</span>"
        "</div>")
        .arg(bg, border, textColor, badgeBg, badgeText,
             friendly.toHtmlEscaped(), muted, tr.toolName.toHtmlEscaped())
        .arg(tr.turnIndex).arg(tr.stepIndex).arg(tr.elapsedMs);

    if (!tr.normalizationNotes.isEmpty()) {
        html += themed(QStringLiteral("<div style='color:#d97706; font-size:8pt; margin-bottom:2px;'>"
                               "⚡ Автонормализация параметров: %1</div>"), dark)
                    .arg(tr.normalizationNotes.join(QStringLiteral(", ")).toHtmlEscaped());
    }
    if (!tr.rawArgs.isEmpty()) {
        html += QStringLiteral("<div style='background:%1; padding:3px 6px; border-radius:4px; "
                               "font-family:Consolas,monospace; font-size:8pt; margin-bottom:2px; white-space:pre-wrap;'>"
                               "<b>Параметры:</b> %2</div>")
                    .arg(codeBg, argsClipped.toHtmlEscaped());
    }
    if (!outClipped.trimmed().isEmpty()) {
        html += QStringLiteral("<div style='font-size:8.5pt; color:%1;'><b>%2:</b> <code>%3</code></div>")
                    .arg(muted,
                         tr.ok ? QStringLiteral("Результат") : QStringLiteral("Ошибка"),
                         outClipped.toHtmlEscaped());
    }
    html += QStringLiteral("</div>");
    return html;
}

QString renderThinkingCardHtml(const AiEvalLlmCallTrace &lt, bool dark, int previewLimit = 1800)
{
    const QString bg = lt.reasoningLoopAborted
        ? (dark ? QStringLiteral("#311b1b") : QStringLiteral("#fff1f2"))
        : (dark ? QStringLiteral("#161b26") : QStringLiteral("#f1f5f9"));
    const QString border = lt.reasoningLoopAborted
        ? QStringLiteral("#e11d48")
        : (dark ? QStringLiteral("#475569") : QStringLiteral("#94a3b8"));
    const QString muted = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#475569");
    const QString body = lt.reasoningSnippet.trimmed();
    const QString snippet = body.size() > previewLimit ? (body.left(previewLimit) + QStringLiteral("…")) : body;

    QString html = QStringLiteral(
        "<div style='margin:4px 0; padding:6px 10px; background:%1; border-left:3px solid %2; "
        "border-radius:6px; color:%3; font-size:8.5pt;'>"
        "<div><b>💭 Рассуждения</b> · Ход %4, шаг %5 · %6 симв. · %7 с (TTFT %8)%9</div>")
        .arg(bg, border, muted)
        .arg(lt.turnIndex).arg(lt.stepIndex)
        .arg(lt.reasoningChars)
        .arg(QString::number(lt.latencyMs / 1000.0, 'f', 1),
             lt.ttftMs >= 0 ? QStringLiteral("%1 мс").arg(lt.ttftMs) : QStringLiteral("—"),
             lt.reasoningLoopAborted
                 ? QStringLiteral(" · <b style='color:#e11d48;'>⛔ CoT Watchdog: %1</b>").arg(lt.loopAbortReason.toHtmlEscaped())
                 : QString());
    if (!snippet.isEmpty()) {
        html += QStringLiteral("<div style='margin-top:3px; white-space:pre-wrap; font-style:italic;'>%1</div>")
                    .arg(snippet.toHtmlEscaped());
    }
    html += QStringLiteral("</div>");
    return html;
}

std::unique_ptr<QSettings> makeEvalFilterSettings(const QString &outputDir)
{
    const QString cleanOut = outputDir.trimmed();
    if (!cleanOut.isEmpty()) {
        QDir().mkpath(cleanOut);
        return std::make_unique<QSettings>(
            QDir(cleanOut).filePath(QStringLiteral("eval_ui_state.ini")),
            QSettings::IniFormat);
    }
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    return std::make_unique<QSettings>(id.settingsOrg, id.settingsApp);
}

QStringList collectPngArtifacts(const AiEvalCaseReport &c)
{
    QStringList out;
    QSet<QString> seen;
    for (const QString &raw : c.generatedArtifacts) {
        const QString cleaned = QDir::cleanPath(raw.trimmed());
        if (cleaned.isEmpty()) continue;
        if (!cleaned.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)) continue;
        const QString key = cleaned.toLower();
        if (seen.contains(key)) continue;
        seen.insert(key);
        out.append(cleaned);
    }
    return out;
}

struct PngComparePair
{
    QString basePath;
    QString candPath;
};

QList<PngComparePair> pairPngArtifacts(const QStringList &basePngs, const QStringList &candPngs)
{
    QList<PngComparePair> pairs;
    QList<bool> candUsed(candPngs.size(), false);
    QList<bool> baseUsed(basePngs.size(), false);

    // 1. Match identical filenames first
    for (int bi = 0; bi < basePngs.size(); ++bi) {
        const QString bName = QFileInfo(basePngs[bi]).fileName().toLower();
        for (int ci = 0; ci < candPngs.size(); ++ci) {
            if (candUsed[ci]) continue;
            if (QFileInfo(candPngs[ci]).fileName().toLower() == bName) {
                pairs.append(PngComparePair{basePngs[bi], candPngs[ci]});
                baseUsed[bi] = true;
                candUsed[ci] = true;
                break;
            }
        }
    }

    // 2. Pair remaining base & candidate renders sequentially
    QStringList remBase;
    QStringList remCand;
    for (int bi = 0; bi < basePngs.size(); ++bi) {
        if (!baseUsed[bi]) remBase.append(basePngs[bi]);
    }
    for (int ci = 0; ci < candPngs.size(); ++ci) {
        if (!candUsed[ci]) remCand.append(candPngs[ci]);
    }
    const int remMax = qMax(remBase.size(), remCand.size());
    for (int i = 0; i < remMax; ++i) {
        PngComparePair p;
        if (i < remBase.size()) p.basePath = remBase[i];
        if (i < remCand.size()) p.candPath = remCand[i];
        pairs.append(p);
    }
    return pairs;
}

double computePngDiffMetrics(const QImage &baseImg, const QImage &candImg)
{
    if (baseImg.isNull() || candImg.isNull() || baseImg.width() <= 0 || baseImg.height() <= 0 ||
        candImg.width() <= 0 || candImg.height() <= 0) {
        return 100.0;
    }

    QImage a = baseImg.convertToFormat(QImage::Format_RGBA8888);
    QImage b = candImg.convertToFormat(QImage::Format_RGBA8888);
    if (a.size() == b.size()) {
        if (a.width() > 256 || a.height() > 256) {
            a = a.scaled(256, 256, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            b = b.scaled(256, 256, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
    } else {
        const int targetW = qBound(1, qMax(a.width(), b.width()), 256);
        const int targetH = qBound(1, qMax(a.height(), b.height()), 256);
        a = a.scaled(targetW, targetH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        b = b.scaled(targetW, targetH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    const int w = qMin(a.width(), b.width());
    const int h = qMin(a.height(), b.height());
    if (w <= 0 || h <= 0) return 100.0;

    qint64 changed = 0;
    const qint64 total = static_cast<qint64>(w) * static_cast<qint64>(h);
    for (int y = 0; y < h; ++y) {
        const uchar *pa = a.constScanLine(y);
        const uchar *pb = b.constScanLine(y);
        for (int x = 0; x < w; ++x) {
            const int off = x * 4;
            const int dr = std::abs(int(pa[off]) - int(pb[off]));
            const int dg = std::abs(int(pa[off + 1]) - int(pb[off + 1]));
            const int db = std::abs(int(pa[off + 2]) - int(pb[off + 2]));
            const int da = std::abs(int(pa[off + 3]) - int(pb[off + 3]));
            if (dr > 8 || dg > 8 || db > 8 || da > 8) {
                ++changed;
            }
        }
    }
    return total > 0 ? (100.0 * double(changed) / double(total)) : 0.0;
}

} // namespace

AiEvalDialog::AiEvalDialog(AiAgentService *service,
                           const AiEvalRunConfig &initialConfig,
                           QWidget *parent,
                           const QList<AiProviderProfile> &availableProfiles,
                           int initialProfileIndex)
    : QDialog(parent)
    , mService(service)
    , mConfig(initialConfig)
    , mAvailableProfiles(availableProfiles)
{
    if (!mService) {
        mService = new AiAgentService(this);
        mOwnService = true;
    }
    if (mAvailableProfiles.isEmpty() && (!mConfig.profile.id.isEmpty() || !mConfig.profile.model.isEmpty())) {
        mAvailableProfiles.append(mConfig.profile);
    }
    int selectedProfIdx = -1;
    if (initialProfileIndex >= 0 && initialProfileIndex < mAvailableProfiles.size()) {
        selectedProfIdx = initialProfileIndex;
    } else if (!mConfig.profile.id.isEmpty()) {
        for (int i = 0; i < mAvailableProfiles.size(); ++i) {
            if (mAvailableProfiles[i].id == mConfig.profile.id) {
                selectedProfIdx = i;
                break;
            }
        }
    }
    if (!mAvailableProfiles.isEmpty()) {
        if (selectedProfIdx < 0) selectedProfIdx = 0;
        mConfig.profile = mAvailableProfiles[selectedProfIdx];
    } else {
        mConfig.profile = AiProviderProfile{};
    }

    mEngine = new AiEvalEngine(mService, this);
    connect(mEngine, &AiEvalEngine::caseStarted, this, &AiEvalDialog::onCaseStarted);
    connect(mEngine, &AiEvalEngine::caseStepProgress, this, &AiEvalDialog::onCaseStepProgress);
    connect(mEngine, &AiEvalEngine::caseStreamDelta, this, &AiEvalDialog::onCaseStreamDelta);
    connect(mEngine, &AiEvalEngine::caseToolExecuted, this, &AiEvalDialog::onCaseToolExecuted);
    connect(mEngine, &AiEvalEngine::caseLlmTurnFinished, this, &AiEvalDialog::onCaseLlmTurnFinished);
    connect(mEngine, &AiEvalEngine::caseFinished, this, &AiEvalDialog::onCaseFinished);
    connect(mEngine, &AiEvalEngine::suiteFinished, this, &AiEvalDialog::onSuiteFinished);

    setWindowTitle(tr("Диагностика и бенчмарк модели (AiCore Eval Studio)"));
    resize(1180, 790);
    const bool dark = isDarkTheme();
    AiDialogTheme::apply(this, dark);

    auto *root = new QVBoxLayout(this);
    root->setSpacing(6);

    // ── Shared Top Configuration Bar ──
    auto *profRow = new QHBoxLayout();
    profRow->setSpacing(6);
    profRow->addWidget(new QLabel(tr("<b>Профиль:</b>"), this));

    mProfileCombo = new QComboBox(this);
    mProfileCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mProfileCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mProfileCombo->setMinimumContentsLength(16);
    if (mAvailableProfiles.isEmpty()) {
        mProfileCombo->addItem(tr("Нет настроенных профилей (добавьте в Настройках)"), -1);
    } else {
        for (int i = 0; i < mAvailableProfiles.size(); ++i) {
            const auto &p = mAvailableProfiles[i];
            const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
            const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
            const bool isCli = AiLlmClient::isCliSubscriptionProvider(p.provider);
            const QString vis = p.supportsVision ? QStringLiteral("👁 ") : QStringLiteral("📝 ");
            const QString cliTag = isCli ? QStringLiteral("[CLI] ") : QString();
            const QString modPart = p.model.trimmed().isEmpty() ? QString() : QStringLiteral(" [%1]").arg(p.model.trimmed());
            const QString warnPart = ready ? QString() : (isCli ? tr(" (CLI не настроен)") : tr(" (нет ключа)"));
            mProfileCombo->addItem(AiPrivacyShield::tierBadge(tier) + QLatin1Char(' ') + vis + cliTag + p.displayName + modPart + warnPart, i);
        }
        mProfileCombo->setCurrentIndex(selectedProfIdx);
    }
    profRow->addWidget(mProfileCombo, 1);

    profRow->addWidget(new QLabel(tr("Рассуждения:"), this));
    mReasoningCombo = new QComboBox(this);
    mReasoningCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    mReasoningCombo->addItem(tr("🧠 Авто"), static_cast<int>(AiReasoningEffort::Auto));
    mReasoningCombo->addItem(tr("🧠 Выкл"), static_cast<int>(AiReasoningEffort::Off));
    mReasoningCombo->addItem(tr("🧠 Низк."), static_cast<int>(AiReasoningEffort::Low));
    mReasoningCombo->addItem(tr("🧠 Средн."), static_cast<int>(AiReasoningEffort::Medium));
    mReasoningCombo->addItem(tr("🧠 Высок."), static_cast<int>(AiReasoningEffort::High));
    mReasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mConfig.reasoningEffort), mReasoningCombo->count() - 1));
    profRow->addWidget(mReasoningCombo, 0);

    profRow->addWidget(new QLabel(tr("Инструменты:"), this));
    mScopeCombo = new QComboBox(this);
    mScopeCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    mScopeCombo->setMinimumWidth(88);
    mScopeCombo->addItem(tr("🤖 Авто"), static_cast<int>(AiToolScope::Auto));
    mScopeCombo->addItem(tr("🧰 Все"), static_cast<int>(AiToolScope::All));
    {
        const int idx = mScopeCombo->findData(static_cast<int>(mConfig.toolScope));
        mScopeCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    profRow->addWidget(mScopeCombo, 0);

    mCompactCheck = new QCheckBox(tr("Компакт-схемы"), this);
    mCompactCheck->setChecked(mConfig.compactTools);
    mCompactCheck->setToolTip(tr("Передаёт сжатые описания параметров инструментов (экономит входные токены)"));
    profRow->addWidget(mCompactCheck);

    profRow->addWidget(new QLabel(tr("Повторов:"), this));
    mRepeatSpin = new QSpinBox(this);
    mRepeatSpin->setRange(1, 5);
    mRepeatSpin->setMinimumWidth(56);
    mRepeatSpin->setValue(qBound(1, mConfig.repeatCount, 5));
    mRepeatSpin->setToolTip(tr("Число повторов каждого выбранного кейса (для замера стабильности и разброса времени)"));
    profRow->addWidget(mRepeatSpin);
    root->addLayout(profRow);

    auto *metaRow = new QHBoxLayout();
    metaRow->setSpacing(8);
    mRunTagEdit = new QLineEdit(this);
    mRunTagEdit->setText(mConfig.runTag);
    mRunTagEdit->setMinimumWidth(140);
    mRunTagEdit->setMaximumWidth(240);
    mRunTagEdit->setPlaceholderText(tr("Тег прогона (напр. после OPT01)..."));
    metaRow->addWidget(mRunTagEdit);

    mMarkBaselineCheck = new QCheckBox(tr("⭐ Закрепить как базу"), this);
    mMarkBaselineCheck->setChecked(mConfig.markAsBaseline);
    mMarkBaselineCheck->setToolTip(tr("Закрепить прогон звёздочкой как базу сравнения A vs B (например, состояние «до правок»)"));
    metaRow->addWidget(mMarkBaselineCheck);

    mHeaderLabel = new QLabel(this);
    mHeaderLabel->setWordWrap(true);
    metaRow->addWidget(mHeaderLabel, 1);

    mMetricsHelpBtn = new QPushButton(tr("❓ О метриках"), this);
    mMetricsHelpBtn->setToolTip(tr("Подробная справка: как считаются Индекс эффективности, Качество, TTFT, Кэш и сравнение A vs B"));
    metaRow->addWidget(mMetricsHelpBtn);
    root->addLayout(metaRow);

    connect(mProfileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0 && idx < mAvailableProfiles.size()) {
            mConfig.profile = mAvailableProfiles[idx];
            refreshSelectedProfileUi();
        }
    });
    connect(mReasoningCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        mConfig.reasoningEffort = AiLlmClient::reasoningEffortFromInt(mReasoningCombo->currentData().toInt());
        refreshSelectedProfileUi();
    });
    connect(mMetricsHelpBtn, &QPushButton::clicked, this, &AiEvalDialog::onMetricsHelpClicked);

    mTabs = new QTabWidget(this);
    root->addWidget(mTabs, 1);

    // =========================================================================
    // TAB 1: Launch & Cases
    // =========================================================================
    auto *tabRun = new QWidget(this);
    auto *runLay = new QVBoxLayout(tabRun);
    runLay->setSpacing(6);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);
    filterRow->addWidget(new QLabel(tr("Бенчмарк:"), tabRun));
    mPresetCombo = new QComboBox(tabRun);
    for (const auto &pr : AiEvalEngine::builtInPresets()) {
        mPresetCombo->addItem(pr.title, pr.id);
        mPresetCombo->setItemData(mPresetCombo->count() - 1, pr.description, Qt::ToolTipRole);
    }
    const int allPresetIdx = mPresetCombo->findData(QStringLiteral("all_builtin"));
    if (allPresetIdx >= 0) mPresetCombo->setCurrentIndex(allPresetIdx);
    filterRow->addWidget(mPresetCombo);

    mCadHardPresetBtn = new QPushButton(tr("🏆 CAD Hard"), tabRun);
    mCadHardPresetBtn->setObjectName(QStringLiteral("aiEvalCadHardBtn"));
    mCadHardPresetBtn->setToolTip(tr("Выбрать сложный CAD-бенчмарк (BENCH01–BENCH03 · cad_hard) для A/B-сравнения моделей и CLI-подписок"));
    filterRow->addWidget(mCadHardPresetBtn);

    mCategoryFilterCombo = new QComboBox(tabRun);
    mCategoryFilterCombo->addItem(tr("Все категории"), QString());
    filterRow->addWidget(mCategoryFilterCombo);

    mSearchEdit = new QLineEdit(tabRun);
    mSearchEdit->setClearButtonEnabled(true);
    mSearchEdit->setPlaceholderText(tr("Поиск кейса (ID, название, описание)..."));
    filterRow->addWidget(mSearchEdit, 1);

    mSelectAllBtn = new QPushButton(tr("Выбрать видимые"), tabRun);
    mSelectNoneBtn = new QPushButton(tr("Снять все"), tabRun);
    mNewCustomCaseBtn = new QPushButton(tr("➕ Новый кейс…"), tabRun);
    mDeleteCustomCaseBtn = new QPushButton(tr("🗑 Удалить"), tabRun);
    runLay->addLayout(filterRow);
    auto *caseRow = new QHBoxLayout();
    caseRow->setSpacing(6);
    caseRow->addWidget(mSelectAllBtn);
    caseRow->addWidget(mSelectNoneBtn);
    caseRow->addWidget(mNewCustomCaseBtn);
    caseRow->addWidget(mDeleteCustomCaseBtn);
    caseRow->addStretch(1);
    runLay->addLayout(caseRow);

    auto *runSplit = new QSplitter(Qt::Vertical, tabRun);

    mTable = new QTableWidget(0, 8, runSplit);
    mTable->setHorizontalHeaderLabels({
        tr("Кейс"), QString(), tr("Категория"), tr("Статус"),
        tr("Проверки"), tr("Шаги / Вызовы"), tr("Скорость / TTFT"), tr("Токены / Цена")
    });
    configureCompactTable(
        mTable,
        {360, 34, 110, 105, 76, 155, 160, 130},
        {
            tr("Название тест-кейса (двойной клик по выполненному кейсу открывает Инспектор прогона)"),
            tr("Быстрый запуск только одного этого кейса"),
            tr("Предметная область / категория теста"),
            tr("Итог прогона: PASS, FAIL или Пропущен"),
            tr("Пройдено объективных проверок артефактов/ответа из всех проверок кейса"),
            tr("Число обращений к LLM, вызовов инструментов (ошибки / автонормализации)"),
            tr("Общее время кейса · скорость генерации (ток/с) · TTFT (задержка 1-го токена)"),
            tr("Входные + выходные токены и стоимость в USD (если провайдер отдаёт usage.cost)")
        });
    mTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    runSplit->addWidget(mTable);

    auto *bottomMonitor = new QWidget(runSplit);
    auto *monLay = new QVBoxLayout(bottomMonitor);
    monLay->setContentsMargins(0, 0, 0, 0);
    monLay->setSpacing(4);
    mProgress = new QProgressBar(bottomMonitor);
    mProgress->setRange(0, 1);
    mProgress->setValue(0);
    monLay->addWidget(mProgress);

    auto *statusKpiRow = new QHBoxLayout();
    mStatusLabel = new QLabel(tr("Готово. Выберите кейсы или нажмите ▶ в строке для одиночного теста."), bottomMonitor);
    mLiveKpiLabel = new QLabel(QString(), bottomMonitor);
    mLiveKpiLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    statusKpiRow->addWidget(mStatusLabel, 1);
    statusKpiRow->addWidget(mLiveKpiLabel, 0);
    monLay->addLayout(statusKpiRow);

    mLiveStreamBanner = new QLabel(bottomMonitor);
    mLiveStreamBanner->setVisible(false);
    mLiveStreamBanner->setWordWrap(false);
    mLiveStreamBanner->setStyleSheet(QStringLiteral(
        "padding: 3px 8px; border-radius: 4px; background: rgba(59,130,246,0.12); "
        "color: #2563eb; font-size: 8.5pt;"));
    monLay->addWidget(mLiveStreamBanner);

    mLiveView = new QTextBrowser(bottomMonitor);
    mLiveView->setOpenLinks(false);
    mLiveView->setOpenExternalLinks(false);
    mLiveView->setMinimumHeight(140);
    mLiveView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(isDarkTheme(), 9));
    mLiveView->setHtml(tr("<div style='color:#64748b; padding:4px;'>"
                          "Во время выполнения кейса здесь в реальном времени отображаются "
                          "потоковые рассуждения, карточки инструментов и ответы модели.</div>"));
    monLay->addWidget(mLiveView, 1);
    runSplit->addWidget(bottomMonitor);
    runSplit->setStretchFactor(0, 3);
    runSplit->setStretchFactor(1, 2);
    runLay->addWidget(runSplit, 1);

    auto *btnRow = new QHBoxLayout();
    mStartBtn = new QPushButton(tr("Запустить выбранные"), tabRun);
    mStartBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Play, dark, true, 12));
    mStartBtn->setProperty("aiRole", QStringLiteral("primary"));
    mAbBatchBtn = new QPushButton(tr("A/B пакет…"), tabRun);
    mAbBatchBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Bolt, dark, false, 12));
    mStopBtn = new QPushButton(tr("Остановить"), tabRun);
    mStopBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Stop, dark, false, 12));
    mOpenReportBtn = new QPushButton(tr("Отчёт (.md)"), tabRun);
    mOpenReportBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::FileText, dark, false, 12));
    mMatrixBtn = new QPushButton(tr("Матрица A/B"), tabRun);
    mMatrixBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Activity, dark, false, 12));
    mOpenFolderBtn = new QPushButton(tr("Папка отчётов"), tabRun);
    mOpenFolderBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, dark, false, 12));
    mCopyPathBtn = new QPushButton(tr("Копировать путь"), tabRun);
    mCopyPathBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Copy, dark, false, 12));

    btnRow->addWidget(mStartBtn);
    btnRow->addWidget(mAbBatchBtn);
    btnRow->addWidget(mStopBtn);
    btnRow->addSpacing(10);
    btnRow->addWidget(mOpenReportBtn);
    btnRow->addWidget(mMatrixBtn);
    btnRow->addWidget(mOpenFolderBtn);
    btnRow->addWidget(mCopyPathBtn);
    btnRow->addStretch(1);
    runLay->addLayout(btnRow);

    mTabs->addTab(tabRun, AiDialogTheme::buttonIcon(AiIcon::Play, dark, false, 12), tr("Запуск и кейсы"));

    // =========================================================================
    // TAB 2: History & Baseline Comparison (A vs B)
    // =========================================================================
    auto *tabHist = new QWidget(this);
    auto *histLay = new QVBoxLayout(tabHist);
    histLay->setSpacing(6);

    auto *histBar = new QHBoxLayout();
    histBar->setSpacing(6);
    histBar->addWidget(new QLabel(tr("<b>База сравнения (A vs B):</b>"), tabHist));
    mBaselineCombo = new QComboBox(tabHist);
    mBaselineCombo->setMinimumWidth(260);
    mBaselineCombo->setToolTip(tr("Прогон A, относительно которого считаются дельты в таблице ниже"));
    histBar->addWidget(mBaselineCombo, 1);

    mToggleBaselineBtn = new QPushButton(tr("⭐ Закрепить базу"), tabHist);
    mToggleBaselineBtn->setToolTip(tr("Закрепить или открепить звёздочкой выбранный в таблице прогон как базу сравнения"));
    mRefreshHistoryBtn = new QPushButton(tr("↻ Обновить"), tabHist);
    mImportBaselineBtn = new QPushButton(tr("📥 Импорт прогона…"), tabHist);
    mExportCsvBtn = new QPushButton(tr("📤 Экспорт CSV…"), tabHist);
    mExportCmpMdBtn = new QPushButton(tr("📄 Сравнение (.md)…"), tabHist);
    mInspectRunBtn = new QPushButton(tr("🔍 Открыть в инспекторе"), tabHist);
    mDeleteRunBtn = new QPushButton(tr("🗑 Удалить"), tabHist);
    mDeleteRunBtn->setObjectName(QStringLiteral("aiEvalDeleteRunBtn"));
    mDeleteRunBtn->setToolTip(tr("Удалить выбранный прогон (или несколько прогонов с Ctrl/Shift) из истории и с диска (Del)"));
    histLay->addLayout(histBar);
    auto *histActions = new QHBoxLayout();
    histActions->setSpacing(6);
    histActions->addWidget(mToggleBaselineBtn);
    histActions->addWidget(mRefreshHistoryBtn);
    histActions->addWidget(mImportBaselineBtn);
    histActions->addWidget(mExportCsvBtn);
    histActions->addWidget(mExportCmpMdBtn);
    histActions->addWidget(mInspectRunBtn);
    histActions->addWidget(mDeleteRunBtn);
    histActions->addStretch(1);
    histLay->addLayout(histActions);

    auto *histSplit = new QSplitter(Qt::Vertical, tabHist);

    mHistoryTable = new QTableWidget(0, 11, histSplit);
    mHistoryTable->setHorizontalHeaderLabels({
        tr("Дата"), tr("Метка / База"), tr("Модель"), tr("Режим"),
        tr("Пройдено"), tr("Качество"), tr("Индекс"),
        tr("Время (LLM/Инстр.)"), tr("Скорость / TTFT"), tr("Токены / Кэш"), tr("Цена")
    });
    configureCompactTable(
        mHistoryTable,
        {135, 135, 220, 125, 100, 76, 68, 145, 135, 140, 72},
        {
            tr("Дата и время завершения прогона"),
            tr("Пользовательский тег прогона или метка закреплённой базы ⭐"),
            tr("Идентификатор модели"),
            tr("Настройки: набор инструментов / компакт-схемы / reasoning"),
            tr("Полностью пройденные кейсы (все проверки OK)"),
            tr("Средняя доля выполненных проверок по кейсам (0–100%)"),
            tr("Индекс эффективности (0–100): 60% Качество проверок + 20% Надёжность (меньше ошибок/LoopBreaker/CoT-абортов) + 20% Скорость."),
            tr("Общее время прогона (отдельно время ответа LLM и время локальных инструментов)"),
            tr("Средняя скорость генерации (ток/с) и задержка первого токена TTFT (мс)"),
            tr("Суммарные входные + выходные токены и % попаданий в Prompt Cache"),
            tr("Суммарная стоимость прогона в USD")
        });
    mHistoryTable->setSelectionMode(QAbstractItemView::ExtendedSelection);
    histSplit->addWidget(mHistoryTable);

    auto *cmpBox = new QWidget(histSplit);
    auto *cmpLay = new QVBoxLayout(cmpBox);
    cmpLay->setContentsMargins(0, 0, 0, 0);
    cmpLay->setSpacing(4);
    mCompareSummaryLabel = new QLabel(tr("Выберите прогон выше и базу сравнения для анализа дельт по общим кейсам."), cmpBox);
    mCompareSummaryLabel->setWordWrap(true);
    cmpLay->addWidget(mCompareSummaryLabel);

    auto *cmpSplit = new QSplitter(Qt::Horizontal, cmpBox);

    mCompareTable = new QTableWidget(0, 9, cmpSplit);
    mCompareTable->setHorizontalHeaderLabels({
        tr("Кейс"), tr("Категория"), tr("Выбранный"), tr("База"),
        tr("Δ Итог"), tr("Время (Выбр / База)"), tr("Скорость"), tr("Шаги (В/Б)"), tr("Токены (В/Б)")
    });
    configureCompactTable(
        mCompareTable,
        {300, 105, 95, 95, 95, 130, 80, 82, 115},
        {
            tr("Общий кейс, присутствующий в обоих сравниваемых прогонах"),
            tr("Категория кейса"),
            tr("Результат выбранного прогона (% проверок)"),
            tr("Результат базового прогона (% проверок)"),
            tr("🔺 Улучшение, 🔻 Регрессия или без изменений"),
            tr("Сравнение времени выполнения кейса"),
            tr("Во сколько раз выбранный прогон быстрее (>1.0×) или медленнее (<1.0×) базы"),
            tr("Сравнение числа LLM-шагов"),
            tr("Сравнение суммарных токенов по кейсу")
        });
    cmpSplit->addWidget(mCompareTable);

    auto *visualBox = new QWidget(cmpSplit);
    auto *visualLay = new QVBoxLayout(visualBox);
    visualLay->setContentsMargins(0, 0, 0, 0);
    visualLay->setSpacing(4);
    mCompareVisualHeader = new QLabel(tr("<b>Визуальное сравнение PNG (База A vs Выбранный B):</b>"), visualBox);
    mCompareVisualHeader->setWordWrap(true);
    visualLay->addWidget(mCompareVisualHeader);

    mCompareVisualView = new QTextBrowser(visualBox);
    mCompareVisualView->setObjectName(QStringLiteral("aiEvalCompareVisualView"));
    mCompareVisualView->setOpenLinks(false);
    mCompareVisualView->setOpenExternalLinks(false);
    mCompareVisualView->setMinimumWidth(340);
    mCompareVisualView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(isDarkTheme(), 9));
    mCompareVisualView->setHtml(tr("<div style='color:#64748b; padding:6px;'>Выберите кейс слева для визуального A/B-сравнения PNG-рендеров.</div>"));
    visualLay->addWidget(mCompareVisualView, 1);

    cmpSplit->addWidget(visualBox);
    cmpSplit->setStretchFactor(0, 3);
    cmpSplit->setStretchFactor(1, 2);
    cmpLay->addWidget(cmpSplit, 1);
    histSplit->addWidget(cmpBox);
    histSplit->setStretchFactor(0, 3);
    histSplit->setStretchFactor(1, 2);
    histLay->addWidget(histSplit, 1);

    mTabs->addTab(tabHist, tr("📊 История и сравнение"));

    // =========================================================================
    // TAB 3: Run & Trace Inspector
    // =========================================================================
    auto *tabInsp = new QWidget(this);
    auto *inspLay = new QVBoxLayout(tabInsp);
    inspLay->setSpacing(6);

    auto *inspTop = new QHBoxLayout();
    mInspectorHeaderLabel = new QLabel(tr("Запустите прогон или выберите прогон из вкладки «История»."), tabInsp);
    mInspectorHeaderLabel->setWordWrap(true);
    mInspectorModeCombo = new QComboBox(tabInsp);
    mInspectorModeCombo->addItem(tr("💬 Вид диалога"), 0);
    mInspectorModeCombo->addItem(tr("🛠 Сырой трейс / JSON"), 1);
    mInspectorModeCombo->setToolTip(tr("Переключение между красивым просмотром диалога с превью и техническим JSON-трейсом"));
    mInspectorOpenMdBtn = new QPushButton(tr("📄 report.md"), tabInsp);
    mInspectorOpenDirBtn = new QPushButton(tr("📂 Папка прогона"), tabInsp);
    inspTop->addWidget(mInspectorHeaderLabel, 1);
    inspTop->addWidget(mInspectorModeCombo, 0);
    inspTop->addWidget(mInspectorOpenMdBtn);
    inspTop->addWidget(mInspectorOpenDirBtn);
    inspLay->addLayout(inspTop);

    auto *inspHSplit = new QSplitter(Qt::Horizontal, tabInsp);
    mInspectorCaseList = new QListWidget(inspHSplit);
    mInspectorCaseList->setMinimumWidth(260);
    inspHSplit->addWidget(mInspectorCaseList);

    auto *inspVSplit = new QSplitter(Qt::Vertical, inspHSplit);

    mInspectorStack = new QStackedWidget(inspVSplit);
    mInspectorDialogView = new QTextBrowser(mInspectorStack);
    mInspectorDialogView->setOpenLinks(false);
    mInspectorDialogView->setOpenExternalLinks(false);
    mInspectorDialogView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(isDarkTheme(), 9));

    mInspectorRawView = new QPlainTextEdit(mInspectorStack);
    mInspectorRawView->setReadOnly(true);
    mInspectorRawView->setFont(QFont(QStringLiteral("Consolas"), 9));

    mInspectorStack->addWidget(mInspectorDialogView);
    mInspectorStack->addWidget(mInspectorRawView);

    auto *artBox = new QWidget(inspVSplit);
    auto *artLay = new QVBoxLayout(artBox);
    artLay->setContentsMargins(0, 0, 0, 0);
    artLay->setSpacing(4);
    auto *artHdr = new QHBoxLayout();
    artHdr->addWidget(new QLabel(tr("<b>Сохранённые артефакты (DWG / PNG / DOCX / XLSX / PDF):</b>"), artBox));
    artHdr->addStretch(1);
    mInspectorOpenArtifactBtn = new QPushButton(tr("Открыть файл"), artBox);
    artHdr->addWidget(mInspectorOpenArtifactBtn);
    artLay->addLayout(artHdr);
    mInspectorArtifactsList = new QListWidget(artBox);
    mInspectorArtifactsList->setMaximumHeight(96);
    artLay->addWidget(mInspectorArtifactsList);

    inspVSplit->addWidget(mInspectorStack);
    inspVSplit->addWidget(artBox);
    inspVSplit->setStretchFactor(0, 5);
    inspVSplit->setStretchFactor(1, 1);

    inspHSplit->addWidget(inspVSplit);
    inspHSplit->setStretchFactor(0, 1);
    inspHSplit->setStretchFactor(1, 3);
    inspLay->addWidget(inspHSplit, 1);

    mTabs->addTab(tabInsp, tr("🔍 Инспектор прогона"));

    auto *footerRow = new QHBoxLayout();
    footerRow->addStretch(1);
    auto *closeBtn = new QPushButton(tr("Закрыть"), this);
    footerRow->addWidget(closeBtn);
    root->addLayout(footerRow);

    // ── Connections ──
    connect(mPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyPresetById(mPresetCombo->currentData().toString());
        saveFilterState();
    });
    if (mCadHardPresetBtn) {
        connect(mCadHardPresetBtn, &QPushButton::clicked, this, [this]() {
            applyPresetById(QStringLiteral("cad_hard"));
        });
    }
    connect(mCategoryFilterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyCaseTableFilters();
        saveFilterState();
    });
    connect(mSearchEdit, &QLineEdit::textChanged, this, [this]() {
        applyCaseTableFilters();
        saveFilterState();
    });
    connect(mSelectAllBtn, &QPushButton::clicked, this, [this]() {
        for (int r = 0; r < mTable->rowCount(); ++r) {
            if (!mTable->isRowHidden(r)) {
                mTable->item(r, 0)->setCheckState(Qt::Checked);
            }
        }
    });
    connect(mSelectNoneBtn, &QPushButton::clicked, this, [this]() {
        for (int r = 0; r < mTable->rowCount(); ++r) {
            mTable->item(r, 0)->setCheckState(Qt::Unchecked);
        }
    });
    connect(mNewCustomCaseBtn, &QPushButton::clicked, this, &AiEvalDialog::onNewCustomCaseClicked);
    connect(mDeleteCustomCaseBtn, &QPushButton::clicked, this, &AiEvalDialog::onDeleteCustomCaseClicked);
    connect(mTable, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row < 0 || row >= mTable->rowCount()) return;
        const QString cid = mTable->item(row, 0)->data(Qt::UserRole).toString();
        if (!mLastSuite.cases.isEmpty()) {
            populateInspector(mLastSuite, cid);
            mTabs->setCurrentIndex(2);
        }
    });
    connect(mTable, &QTableWidget::itemSelectionChanged, this, &AiEvalDialog::updateActionButtons);

    connect(mStartBtn, &QPushButton::clicked, this, &AiEvalDialog::onStartClicked);
    connect(mAbBatchBtn, &QPushButton::clicked, this, &AiEvalDialog::onAbBatchClicked);
    connect(mStopBtn, &QPushButton::clicked, this, &AiEvalDialog::onStopClicked);
    connect(mOpenReportBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenReportClicked);
    connect(mMatrixBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenMatrixClicked);
    connect(mOpenFolderBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenFolderClicked);
    connect(mCopyPathBtn, &QPushButton::clicked, this, &AiEvalDialog::onCopyPathClicked);

    connect(mHistoryTable, &QTableWidget::itemSelectionChanged, this, &AiEvalDialog::onHistorySelectionChanged);
    connect(mHistoryTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        onInspectSelectedRunClicked();
    });
    connect(mBaselineCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onBaselineComboChanged();
    });
    connect(mCompareTable, &QTableWidget::itemSelectionChanged, this, &AiEvalDialog::updateComparisonVisualPreview);
    connect(mCompareVisualView, &QTextBrowser::anchorClicked, this, &AiEvalDialog::onCompareVisualAnchorClicked);
    connect(mToggleBaselineBtn, &QPushButton::clicked, this, &AiEvalDialog::onToggleBaselineClicked);
    connect(mRefreshHistoryBtn, &QPushButton::clicked, this, &AiEvalDialog::reloadHistory);
    connect(mImportBaselineBtn, &QPushButton::clicked, this, &AiEvalDialog::onImportBaselineClicked);
    connect(mExportCsvBtn, &QPushButton::clicked, this, &AiEvalDialog::onExportCsvClicked);
    connect(mExportCmpMdBtn, &QPushButton::clicked, this, &AiEvalDialog::onExportCompareMdClicked);
    connect(mInspectRunBtn, &QPushButton::clicked, this, &AiEvalDialog::onInspectSelectedRunClicked);
    connect(mDeleteRunBtn, &QPushButton::clicked, this, &AiEvalDialog::onDeleteRunClicked);
    new QShortcut(QKeySequence::Delete, mHistoryTable, this, &AiEvalDialog::onDeleteRunClicked, Qt::WidgetWithChildrenShortcut);

    connect(mInspectorModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (mInspectorStack && idx >= 0 && idx < mInspectorStack->count()) {
            mInspectorStack->setCurrentIndex(idx);
        }
    });
    connect(mInspectorCaseList, &QListWidget::currentRowChanged, this, [this](int) {
        onInspectorCaseSelectionChanged();
    });
    connect(mInspectorDialogView, &QTextBrowser::anchorClicked, this, &AiEvalDialog::onInspectorAnchorClicked);
    connect(mInspectorArtifactsList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) {
        onOpenSelectedArtifact();
    });
    connect(mInspectorOpenArtifactBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenSelectedArtifact);
    connect(mInspectorOpenMdBtn, &QPushButton::clicked, this, [this]() {
        if (!mInspectedSuite.markdownReportPath.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(mInspectedSuite.markdownReportPath));
        }
    });
    connect(mInspectorOpenDirBtn, &QPushButton::clicked, this, [this]() {
        const QString d = !mInspectedSuite.runDir.isEmpty() ? mInspectedSuite.runDir : effectiveReportsDir();
        QDesktopServices::openUrl(QUrl::fromLocalFile(d));
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

    refreshSelectedProfileUi();
    reloadCasesTable();
    restoreFilterState();
    reloadHistory();
    updateActionButtons();
}

AiEvalDialog::~AiEvalDialog()
{
    saveFilterState();
    mBatchQueue.clear();
    if (mEngine && mEngine->isRunning()) {
        mEngine->stopSuite();
    }
}

bool AiEvalDialog::isDarkTheme() const
{
    return palette().color(QPalette::Window).lightness() < 128;
}

QString AiEvalDialog::metricsHelpHtml(bool dark)
{
    const QString textCol = dark ? QStringLiteral("#e2e8f0") : QStringLiteral("#0f172a");
    const QString cardBg = dark ? QStringLiteral("#161b26") : QStringLiteral("#f8fafc");
    const QString borderCol = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    return QStringLiteral(
        "<div style='color:%1; font-size:9.5pt; line-height:1.45;'>"
        "<h2 style='margin-top:0;'>Расшифровка метрик диагностики моделей</h2>"
        "<div style='background:%2; border:1px solid %3; border-radius:6px; padding:8px 12px; margin-bottom:10px;'>"
        "<b>Индекс эффективности (0–100)</b> — сводный балл для быстрого сравнения A vs B:<br>"
        "• <b>60%</b> — <b>Качество проверок</b> (средняя доля пройденных детерминированных проверок по кейсам);<br>"
        "• <b>20%</b> — <b>Надёжность агента</b> (штраф за ошибки инструментов, ошибки JSON-парсинга, блокировки LoopBreaker ×2 и срабатывания CoT Watchdog ×2);<br>"
        "• <b>20%</b> — <b>Скорость</b> (<code>20 / (1 + ср. время кейса / 45 с)</code>)."
        "</div>"
        "<ul>"
        "<li><b>Пройдено (PASS):</b> доля кейсов, в которых выполнены <b>все 100%</b> проверок без критических ошибок.</li>"
        "<li><b>Качество (%):</b> средний % выполненных проверок — показывает прогресс, даже если в сложном кейсе не хватило 1 проверки из 5.</li>"
        "<li><b>TTFT (мс):</b> Time To First Token — задержка до первого токена/чанка стриминга от модели.</li>"
        "<li><b>Время (LLM / Инстр.):</b> отдельно суммарное время ожидания сети/модели и время локальной работы наших движков (DWG/Word/Excel/PDF).</li>"
        "<li><b>Скорость (ток/с):</b> выходная генерация <code>completion_tokens / llm_elapsed_sec</code>.</li>"
        "<li><b>Токены / Кэш (%):</b> вход + выход и доля переиспользованного провайдером контекста (Prompt Cache Hit %).</li>"
        "<li><b>База сравнения (A vs B):</b> любой прогон можно закрепить звёздочкой ⭐ (например, состояние «до правок» или другую модель) — таблица дельт показывает регрессии 🔻, улучшения 🔺 и ускорение <code>×</code> только по пересечению общих кейсов.</li>"
        "</ul>"
        "</div>")
        .arg(textCol, cardBg, borderCol);
}

void AiEvalDialog::onMetricsHelpClicked()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Справка по метрикам Eval Studio"));
    dlg.resize(650, 500);
    auto *lay = new QVBoxLayout(&dlg);
    auto *browser = new QTextBrowser(&dlg);
    browser->setHtml(metricsHelpHtml(isDarkTheme()));
    lay->addWidget(browser, 1);
    auto *btns = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);
    dlg.exec();
}

QString AiEvalDialog::effectiveReportsDir() const
{
    return mConfig.outputDir.trimmed().isEmpty()
        ? AiEvalEngine::defaultReportsDir()
        : mConfig.outputDir.trimmed();
}

QString AiEvalDialog::effectiveCustomCasesDir() const
{
    return mConfig.customCasesDir.trimmed().isEmpty()
        ? AiEvalStore::defaultCustomCasesDir()
        : mConfig.customCasesDir.trimmed();
}

void AiEvalDialog::reloadCasesTable()
{
    QSet<QString> previouslyChecked;
    const bool hadRows = (mTable->rowCount() > 0);
    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (mTable->item(r, 0)->checkState() == Qt::Checked) {
            previouslyChecked.insert(mTable->item(r, 0)->data(Qt::UserRole).toString());
        }
    }
    const QSet<QString> initialSelected(mConfig.selectedCaseIds.begin(), mConfig.selectedCaseIds.end());

    mAllCaseSpecs = AiEvalEngine::allAvailableCases(effectiveCustomCasesDir());
    mCaseIdToRow.clear();
    mRowRunButtons.clear();
    mTable->setRowCount(mAllCaseSpecs.size());

    QStringList categories;
    for (int i = 0; i < mAllCaseSpecs.size(); ++i) {
        const auto &cs = mAllCaseSpecs[i];
        mCaseIdToRow.insert(cs.id, i);
        if (!cs.category.isEmpty() && !categories.contains(cs.category)) {
            categories.append(cs.category);
        }

        const QString titleText = cs.isCustom ? (QStringLiteral("[польз.] ") + cs.title) : cs.title;
        auto *titleItem = new QTableWidgetItem(titleText);
        titleItem->setFlags(titleItem->flags() | Qt::ItemIsUserCheckable);
        bool shouldCheck = true;
        if (hadRows) {
            shouldCheck = previouslyChecked.contains(cs.id);
        } else if (!initialSelected.isEmpty()) {
            shouldCheck = initialSelected.contains(cs.id);
        }
        titleItem->setCheckState(shouldCheck ? Qt::Checked : Qt::Unchecked);
        titleItem->setData(Qt::UserRole, cs.id);
        titleItem->setData(Qt::UserRole + 1, cs.isCustom);
        titleItem->setToolTip(QStringLiteral("[%1] %2").arg(cs.id, cs.description));
        mTable->setItem(i, 0, titleItem);

        auto *runOneBtn = new QPushButton(mTable);
        runOneBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Play, isDarkTheme(), false, 10));
        runOneBtn->setIconSize(QSize(10, 10));
        runOneBtn->setStyleSheet(QStringLiteral("padding: 0px; margin: 1px;"));
        runOneBtn->setFixedSize(24, 20);
        runOneBtn->setToolTip(tr("Запустить только этот кейс (%1)").arg(cs.id));
        const QString cid = cs.id;
        connect(runOneBtn, &QPushButton::clicked, this, [this, cid]() {
            if (!AiSettingsDialog::isProfileReadyForChat(mConfig.profile)) {
                QMessageBox::warning(
                    this,
                    tr("Не задан API-ключ"),
                    tr("Для выбранного облачного профиля «%1» не указан API-ключ.").arg(mConfig.profile.displayName));
                return;
            }
            startSingleCaseById(cid);
        });
        mTable->setCellWidget(i, 1, runOneBtn);
        mRowRunButtons.append(runOneBtn);

        mTable->setItem(i, 2, new QTableWidgetItem(cs.category));
        mTable->setItem(i, 3, new QTableWidgetItem(tr("Ожидает")));
        mTable->setItem(i, 4, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 5, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 6, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 7, new QTableWidgetItem(QStringLiteral("—")));
    }

    std::sort(categories.begin(), categories.end());
    {
        const QSignalBlocker blk(mCategoryFilterCombo);
        const QString prevCat = mCategoryFilterCombo->currentData().toString();
        mCategoryFilterCombo->clear();
        mCategoryFilterCombo->addItem(tr("Все категории"), QString());
        for (const QString &cat : categories) {
            mCategoryFilterCombo->addItem(cat, cat);
        }
        const int idx = mCategoryFilterCombo->findData(prevCat);
        mCategoryFilterCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }

    applyCaseTableFilters();
    updateActionButtons();
}

void AiEvalDialog::applyCaseTableFilters()
{
    const QString cat = mCategoryFilterCombo ? mCategoryFilterCombo->currentData().toString() : QString();
    const QString query = mSearchEdit ? mSearchEdit->text().trimmed().toLower() : QString();

    for (int r = 0; r < mTable->rowCount(); ++r) {
        const auto *it = mTable->item(r, 0);
        const QString cid = it->data(Qt::UserRole).toString().toLower();
        const QString title = it->text().toLower();
        const QString desc = it->toolTip().toLower();
        const QString rowCat = mTable->item(r, 2)->text();

        const bool catOk = cat.isEmpty() || (rowCat == cat);
        const bool qOk = query.isEmpty() || cid.contains(query) || title.contains(query) || desc.contains(query);
        mTable->setRowHidden(r, !(catOk && qOk));
    }
}

void AiEvalDialog::applyPresetById(const QString &presetId)
{
    if (mPresetCombo) {
        const QSignalBlocker blk(mPresetCombo);
        const int idx = mPresetCombo->findData(presetId);
        if (idx >= 0) mPresetCombo->setCurrentIndex(idx);
    }
    QSet<QString> targetIds;
    bool selectAll = (presetId == QLatin1String("all_builtin"));
    if (!selectAll) {
        for (const auto &pr : AiEvalEngine::builtInPresets()) {
            if (pr.id == presetId) {
                if (pr.caseIds.isEmpty()) {
                    selectAll = true;
                } else {
                    targetIds = QSet<QString>(pr.caseIds.begin(), pr.caseIds.end());
                }
                break;
            }
        }
    }
    for (int r = 0; r < mTable->rowCount(); ++r) {
        const QString cid = mTable->item(r, 0)->data(Qt::UserRole).toString();
        mTable->item(r, 0)->setCheckState((selectAll || targetIds.contains(cid)) ? Qt::Checked : Qt::Unchecked);
    }
    if (!mRestoringFilters) {
        saveFilterState();
    }
}

void AiEvalDialog::setCategoryFilter(const QString &category)
{
    if (!mCategoryFilterCombo) return;
    int idx = category.trimmed().isEmpty() ? 0 : mCategoryFilterCombo->findData(category);
    if (idx < 0) idx = 0;
    if (mCategoryFilterCombo->currentIndex() != idx) {
        mCategoryFilterCombo->setCurrentIndex(idx);
    } else {
        applyCaseTableFilters();
        if (!mRestoringFilters) saveFilterState();
    }
}

QString AiEvalDialog::categoryFilter() const
{
    return mCategoryFilterCombo ? mCategoryFilterCombo->currentData().toString() : QString();
}

void AiEvalDialog::setSearchFilter(const QString &text)
{
    if (mSearchEdit) {
        if (mSearchEdit->text() == text) {
            applyCaseTableFilters();
            if (!mRestoringFilters) saveFilterState();
        } else {
            mSearchEdit->setText(text);
        }
    } else {
        applyCaseTableFilters();
    }
}

QString AiEvalDialog::searchFilter() const
{
    return mSearchEdit ? mSearchEdit->text() : QString();
}

QString AiEvalDialog::activePresetId() const
{
    return mPresetCombo ? mPresetCombo->currentData().toString() : QString();
}

QStringList AiEvalDialog::availablePresetIds() const
{
    QStringList out;
    if (!mPresetCombo) return out;
    for (int i = 0; i < mPresetCombo->count(); ++i) {
        const QString id = mPresetCombo->itemData(i).toString().trimmed();
        if (!id.isEmpty()) out.append(id);
    }
    return out;
}

QStringList AiEvalDialog::checkedCaseIds() const
{
    QStringList out;
    if (!mTable) return out;
    for (int r = 0; r < mTable->rowCount(); ++r) {
        const auto *it = mTable->item(r, 0);
        if (it && it->checkState() == Qt::Checked) {
            const QString cid = it->data(Qt::UserRole).toString();
            if (!cid.isEmpty()) out.append(cid);
        }
    }
    return out;
}

QList<AiEvalRunConfig> AiEvalDialog::buildAbBatchConfigsForProfiles(const QStringList &profileIds,
                                                                    const QString &presetIdOverride) const
{
    QList<AiEvalRunConfig> batch;
    const QString ov = presetIdOverride.trimmed();
    const QString effPreset = ov.isEmpty() ? activePresetId() : ov;
    QStringList selectedIds;

    if (!ov.isEmpty()) {
        bool foundPreset = false;
        for (const auto &pr : AiEvalEngine::builtInPresets()) {
            if (pr.id == ov) {
                foundPreset = true;
                if (!pr.caseIds.isEmpty()) {
                    selectedIds = pr.caseIds;
                } else {
                    for (const auto &sp : mAllCaseSpecs) {
                        selectedIds.append(sp.id);
                    }
                    if (selectedIds.isEmpty()) {
                        for (const auto &sp : AiEvalEngine::builtInCases()) {
                            selectedIds.append(sp.id);
                        }
                    }
                }
                break;
            }
        }
        if (!foundPreset) return batch;
    } else {
        selectedIds = checkedCaseIds();
    }

    if (selectedIds.isEmpty()) return batch;

    const AiEvalRunConfig baseCfg = buildConfigFromUi(selectedIds, effPreset);
    for (const auto &p : mAvailableProfiles) {
        if (!profileIds.isEmpty() && !profileIds.contains(p.id)) {
            continue;
        }
        if (!AiSettingsDialog::isProfileReadyForChat(p)) {
            continue;
        }
        AiEvalRunConfig c = baseCfg;
        c.profile = p;
        c.markAsBaseline = false;
        c.presetId = effPreset;
        const bool isCli = AiLlmClient::isCliSubscriptionProvider(p.provider);
        c.runTag = isCli
            ? QStringLiteral("A/B [CLI] %1").arg(p.displayName)
            : QStringLiteral("A/B %1").arg(p.displayName);
        batch.append(c);
    }
    return batch;
}

void AiEvalDialog::saveFilterState() const
{
    if (mRestoringFilters) return;
    std::unique_ptr<QSettings> st = makeEvalFilterSettings(mConfig.outputDir);
    if (!st) return;
    if (mPresetCombo) {
        st->setValue(QStringLiteral("eval_dialog/preset_id"), mPresetCombo->currentData().toString());
    }
    if (mCategoryFilterCombo) {
        st->setValue(QStringLiteral("eval_dialog/category"), mCategoryFilterCombo->currentData().toString());
    }
    if (mSearchEdit) {
        st->setValue(QStringLiteral("eval_dialog/search_text"), mSearchEdit->text());
    }
    st->sync();
}

void AiEvalDialog::restoreFilterState()
{
    std::unique_ptr<QSettings> st = makeEvalFilterSettings(mConfig.outputDir);
    if (!st) return;

    mRestoringFilters = true;
    auto resetGuard = qScopeGuard([this]() { mRestoringFilters = false; });

    const QString savedPreset = st->value(QStringLiteral("eval_dialog/preset_id")).toString().trimmed();
    if (!savedPreset.isEmpty() && mConfig.selectedCaseIds.isEmpty() && mPresetCombo) {
        if (mPresetCombo->findData(savedPreset) >= 0) {
            applyPresetById(savedPreset);
        }
    }

    if (mCategoryFilterCombo && st->contains(QStringLiteral("eval_dialog/category"))) {
        const QString savedCat = st->value(QStringLiteral("eval_dialog/category")).toString();
        const QSignalBlocker b(mCategoryFilterCombo);
        const int catIdx = mCategoryFilterCombo->findData(savedCat);
        mCategoryFilterCombo->setCurrentIndex(catIdx >= 0 ? catIdx : 0);
    }

    if (mSearchEdit && st->contains(QStringLiteral("eval_dialog/search_text"))) {
        const QString savedSearch = st->value(QStringLiteral("eval_dialog/search_text")).toString();
        const QSignalBlocker b(mSearchEdit);
        mSearchEdit->setText(savedSearch);
    }

    applyCaseTableFilters();
}

int AiEvalDialog::visibleCaseCount() const
{
    int cnt = 0;
    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (!mTable->isRowHidden(r)) ++cnt;
    }
    return cnt;
}

int AiEvalDialog::checkedCaseCount() const
{
    int cnt = 0;
    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (mTable->item(r, 0)->checkState() == Qt::Checked) ++cnt;
    }
    return cnt;
}

int AiEvalDialog::historyRunCount() const
{
    return mHistoryEntries.size();
}

int AiEvalDialog::comparisonDeltaRowCount() const
{
    return mCompareTable ? mCompareTable->rowCount() : 0;
}

bool AiEvalDialog::selectComparisonCaseById(const QString &caseId)
{
    if (!mCompareTable || caseId.trimmed().isEmpty()) return false;
    for (int r = 0; r < mCompareTable->rowCount(); ++r) {
        QTableWidgetItem *it = mCompareTable->item(r, 0);
        if (it && it->data(Qt::UserRole).toString() == caseId) {
            mCompareTable->selectRow(r);
            updateComparisonVisualPreview();
            return true;
        }
    }
    return false;
}

QString AiEvalDialog::comparisonSummaryText() const
{
    return mCompareSummaryLabel ? mCompareSummaryLabel->text() : QString();
}

QString AiEvalDialog::comparisonVisualHtml() const
{
    return mCompareVisualView ? mCompareVisualView->toHtml() : QString();
}

int AiEvalDialog::comparisonVisualPairCount() const
{
    return mLastCompareVisualPairs;
}

double AiEvalDialog::comparisonVisualDiffPct() const
{
    return mLastCompareVisualDiffPct;
}

QString AiEvalDialog::inspectorTraceText() const
{
    return mInspectorRawView ? mInspectorRawView->toPlainText() : QString();
}

QString AiEvalDialog::inspectorDialogHtml() const
{
    return mInspectorDialogView ? mInspectorDialogView->toHtml() : QString();
}

QString AiEvalDialog::liveTranscriptHtml() const
{
    return mLiveView ? mLiveView->toHtml() : QString();
}

QString AiEvalDialog::historyColumnToolTip(int column) const
{
    if (!mHistoryTable || column < 0 || column >= mHistoryTable->columnCount()) return QString();
    QTableWidgetItem *hi = mHistoryTable->horizontalHeaderItem(column);
    return hi ? hi->toolTip() : QString();
}

int AiEvalDialog::caseTableRowHeight() const
{
    return (mTable && mTable->verticalHeader()) ? mTable->verticalHeader()->defaultSectionSize() : 0;
}

int AiEvalDialog::pendingBatchCount() const
{
    return mBatchQueue.size();
}

void AiEvalDialog::refreshSelectedProfileUi()
{
    if (!mHeaderLabel) return;
    const auto &p = mConfig.profile;
    const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
    const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
    const QString warnHtml = ready
        ? QString()
        : themed(tr(" <span style='color:#dc2626; font-weight:bold;'>⚠ Не задан API-ключ</span>"), isDarkTheme());
    mHeaderLabel->setText(
        tr("<b>Модель:</b> <code>%1</code> · %2 · %3 · reasoning: <b>%4</b>%5")
            .arg(p.model.trimmed().isEmpty() ? tr("(не указана)") : p.model.toHtmlEscaped(),
                 AiPrivacyShield::tierBadge(tier),
                 p.supportsVision ? tr("👁 Vision") : tr("📝 Текст + OCR"),
                 AiLlmClient::reasoningEffortLabel(mConfig.reasoningEffort).toHtmlEscaped(),
                 warnHtml));
}

void AiEvalDialog::updateActionButtons()
{
    const bool running = (mEngine && mEngine->isRunning()) || !mBatchQueue.isEmpty();
    mStartBtn->setEnabled(!running);
    mAbBatchBtn->setEnabled(!running);
    mStopBtn->setEnabled(running);
    if (mProfileCombo) mProfileCombo->setEnabled(!running);
    if (mReasoningCombo) mReasoningCombo->setEnabled(!running);
    mScopeCombo->setEnabled(!running);
    mCompactCheck->setEnabled(!running);
    if (mRepeatSpin) mRepeatSpin->setEnabled(!running);
    if (mRunTagEdit) mRunTagEdit->setEnabled(!running);
    if (mMarkBaselineCheck) mMarkBaselineCheck->setEnabled(!running);
    if (mPresetCombo) mPresetCombo->setEnabled(!running);
    if (mCadHardPresetBtn) mCadHardPresetBtn->setEnabled(!running);
    mSelectAllBtn->setEnabled(!running);
    mSelectNoneBtn->setEnabled(!running);
    if (mNewCustomCaseBtn) mNewCustomCaseBtn->setEnabled(!running);
    for (QPushButton *rb : mRowRunButtons) {
        if (rb) rb->setEnabled(!running);
    }

    bool canDeleteSelectedCustom = false;
    if (!running && mTable && mTable->currentRow() >= 0 && mTable->currentRow() < mTable->rowCount()) {
        canDeleteSelectedCustom = mTable->item(mTable->currentRow(), 0)->data(Qt::UserRole + 1).toBool();
    }
    if (mDeleteCustomCaseBtn) mDeleteCustomCaseBtn->setEnabled(canDeleteSelectedCustom);

    const bool hasReport = !mLastSuite.markdownReportPath.isEmpty() && QFileInfo::exists(mLastSuite.markdownReportPath);
    mOpenReportBtn->setEnabled(!running && hasReport);
    mMatrixBtn->setEnabled(!running);
    mCopyPathBtn->setEnabled(!running && hasReport);
    mOpenFolderBtn->setEnabled(!running);

    const bool hasHistSel = mHistoryTable && mHistoryTable->currentRow() >= 0 &&
                            mHistoryTable->currentRow() < mHistoryEntries.size();
    if (mToggleBaselineBtn) mToggleBaselineBtn->setEnabled(!running && hasHistSel);
    if (mInspectRunBtn) mInspectRunBtn->setEnabled(hasHistSel);
    if (mDeleteRunBtn) mDeleteRunBtn->setEnabled(!running && hasHistSel);
    if (mExportCsvBtn) mExportCsvBtn->setEnabled(!mHistoryEntries.isEmpty());
    if (mExportCmpMdBtn) mExportCmpMdBtn->setEnabled(mHasLastComparison);
    if (mInspectorOpenMdBtn) {
        mInspectorOpenMdBtn->setEnabled(!mInspectedSuite.markdownReportPath.isEmpty() &&
                                        QFileInfo::exists(mInspectedSuite.markdownReportPath));
    }
}

AiEvalRunConfig AiEvalDialog::buildConfigFromUi(const QStringList &selectedIds, const QString &presetId) const
{
    AiEvalRunConfig cfg = mConfig;
    if (mProfileCombo) {
        const int pIdx = mProfileCombo->currentIndex();
        if (pIdx >= 0 && pIdx < mAvailableProfiles.size()) {
            cfg.profile = mAvailableProfiles[pIdx];
        }
    }
    if (mReasoningCombo) {
        cfg.reasoningEffort = AiLlmClient::reasoningEffortFromInt(mReasoningCombo->currentData().toInt());
    }
    if (mScopeCombo) {
        cfg.toolScope = AiAgentService::toolScopeFromInt(mScopeCombo->currentData().toInt());
    }
    if (mCompactCheck) {
        cfg.compactTools = mCompactCheck->isChecked();
    }
    if (mRepeatSpin) {
        cfg.repeatCount = qBound(1, mRepeatSpin->value(), 5);
    }
    if (mRunTagEdit) {
        cfg.runTag = mRunTagEdit->text().trimmed();
    }
    if (mMarkBaselineCheck) {
        cfg.markAsBaseline = mMarkBaselineCheck->isChecked();
        if (cfg.markAsBaseline && cfg.baselineLabel.trimmed().isEmpty()) {
            cfg.baselineLabel = cfg.runTag.isEmpty() ? cfg.profile.model : cfg.runTag;
        }
    }
    cfg.selectedCaseIds = selectedIds;
    cfg.presetId = presetId;
    cfg.outputDir = effectiveReportsDir();
    cfg.customCasesDir = effectiveCustomCasesDir();
    return cfg;
}

void AiEvalDialog::startSingleCaseById(const QString &caseId)
{
    if ((mEngine && mEngine->isRunning()) || !mBatchQueue.isEmpty()) return;
    if (caseId.trimmed().isEmpty()) return;

    const int row = mCaseIdToRow.value(caseId, -1);
    for (int r = 0; r < mTable->rowCount(); ++r) {
        mTable->item(r, 3)->setText(r == row ? tr("В очереди") : tr("—"));
        mTable->item(r, 4)->setText(QStringLiteral("—"));
        mTable->item(r, 5)->setText(QStringLiteral("—"));
        mTable->item(r, 6)->setText(QStringLiteral("—"));
        mTable->item(r, 7)->setText(QStringLiteral("—"));
    }

    const AiEvalRunConfig cfg = buildConfigFromUi({caseId}, QStringLiteral("single"));
    enqueueBatchConfigs({cfg});
}

void AiEvalDialog::onStartClicked()
{
    if (mProfileCombo) {
        const int pIdx = mProfileCombo->currentIndex();
        if (pIdx >= 0 && pIdx < mAvailableProfiles.size()) {
            mConfig.profile = mAvailableProfiles[pIdx];
        }
    }
    if (!AiSettingsDialog::isProfileReadyForChat(mConfig.profile)) {
        QMessageBox::warning(
            this,
            tr("Не задан API-ключ"),
            tr("Для выбранного облачного профиля «%1» не указан API-ключ.\nВыберите другой профиль в списке сверху или укажите ключ в Настройках.")
                .arg(mConfig.profile.displayName));
        return;
    }

    QStringList selected;
    for (int i = 0; i < mTable->rowCount(); ++i) {
        if (mTable->item(i, 0)->checkState() == Qt::Checked) {
            selected.append(mTable->item(i, 0)->data(Qt::UserRole).toString());
            mTable->item(i, 3)->setText(tr("В очереди"));
            mTable->item(i, 4)->setText(QStringLiteral("—"));
            mTable->item(i, 5)->setText(QStringLiteral("—"));
            mTable->item(i, 6)->setText(QStringLiteral("—"));
            mTable->item(i, 7)->setText(QStringLiteral("—"));
        } else {
            mTable->item(i, 3)->setText(tr("Не выбран"));
        }
    }
    if (selected.isEmpty()) {
        QMessageBox::information(this, tr("Нет выбранных кейсов"), tr("Отметьте хотя бы один кейс для запуска диагностики."));
        return;
    }

    const QString prId = mPresetCombo ? mPresetCombo->currentData().toString() : QString();
    enqueueBatchConfigs({buildConfigFromUi(selected, prId)});
}

void AiEvalDialog::onAbBatchClicked()
{
    QStringList selected;
    for (int i = 0; i < mTable->rowCount(); ++i) {
        if (mTable->item(i, 0)->checkState() == Qt::Checked) {
            selected.append(mTable->item(i, 0)->data(Qt::UserRole).toString());
        }
    }
    if (selected.isEmpty()) {
        QMessageBox::information(this, tr("Нет выбранных кейсов"), tr("Отметьте кейсы, которые нужно прогнать в A/B-пакете."));
        return;
    }

    const QString curPreset = activePresetId();
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Пакетный A/B прогон (%1 кейсов)").arg(selected.size()));
    dlg.resize(480, 380);
    auto *lay = new QVBoxLayout(&dlg);

    auto *presetHint = new QLabel(
        curPreset == QLatin1String("cad_hard")
            ? tr("<b>Пресет:</b> <code>cad_hard</code> (BENCH01–BENCH03 · сложный CAD A/B моделей и CLI-подписок)")
            : tr("<b>Пресет:</b> <code>%1</code> · выбрано кейсов: %2").arg(curPreset.isEmpty() ? QStringLiteral("custom") : curPreset.toHtmlEscaped()).arg(selected.size()),
        &dlg);
    presetHint->setWordWrap(true);
    lay->addWidget(presetHint);

    auto *rbReasoning = new QRadioButton(tr("Сравнить режимы рассуждений на текущей модели (%1)").arg(mConfig.profile.model), &dlg);
    auto *rbProfiles = new QRadioButton(tr("Сравнить профили моделей и CLI-подписки"), &dlg);
    lay->addWidget(rbReasoning);

    auto *rWidget = new QWidget(&dlg);
    auto *rLay = new QHBoxLayout(rWidget);
    rLay->setContentsMargins(20, 0, 0, 6);
    auto *chkOff = new QCheckBox(tr("Выкл (Off)"), rWidget);
    auto *chkLow = new QCheckBox(tr("Низк. (Low)"), rWidget);
    auto *chkMed = new QCheckBox(tr("Средн. (Medium)"), rWidget);
    auto *chkHigh = new QCheckBox(tr("Высок. (High)"), rWidget);
    chkLow->setChecked(true);
    chkMed->setChecked(true);
    rLay->addWidget(chkOff);
    rLay->addWidget(chkLow);
    rLay->addWidget(chkMed);
    rLay->addWidget(chkHigh);
    lay->addWidget(rWidget);

    lay->addWidget(rbProfiles);
    auto *profList = new QListWidget(&dlg);
    int readyProfilesCount = 0;
    for (int i = 0; i < mAvailableProfiles.size(); ++i) {
        const auto &p = mAvailableProfiles[i];
        const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
        const bool isCli = AiLlmClient::isCliSubscriptionProvider(p.provider);
        if (ready) ++readyProfilesCount;
        const QString cliPrefix = isCli ? QStringLiteral("[CLI] ") : QString();
        const QString warnPart = ready ? QString() : (isCli ? tr(" (CLI не настроен)") : tr(" (нет ключа)"));
        auto *item = new QListWidgetItem(QStringLiteral("%1%2 [%3]%4")
                                             .arg(cliPrefix, p.displayName, p.model, warnPart),
                                         profList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(ready ? Qt::Checked : Qt::Unchecked);
        item->setData(Qt::UserRole, i);
    }
    const bool preferProfilesAb = (curPreset == QLatin1String("cad_hard") && readyProfilesCount >= 2);
    rbReasoning->setChecked(!preferProfilesAb);
    rbProfiles->setChecked(preferProfilesAb);
    rWidget->setEnabled(!preferProfilesAb);
    profList->setEnabled(preferProfilesAb);
    lay->addWidget(profList, 1);

    connect(rbReasoning, &QRadioButton::toggled, &dlg, [rWidget, profList](bool on) {
        rWidget->setEnabled(on);
        profList->setEnabled(!on);
    });

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    btns->button(QDialogButtonBox::Ok)->setText(tr("▶ Запустить A/B пакет"));
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);

    if (dlg.exec() != QDialog::Accepted) return;

    const QString prId = mPresetCombo ? mPresetCombo->currentData().toString() : QString();
    const AiEvalRunConfig baseCfg = buildConfigFromUi(selected, prId);
    QList<AiEvalRunConfig> batch;

    if (rbReasoning->isChecked()) {
        if (!AiSettingsDialog::isProfileReadyForChat(baseCfg.profile)) {
            QMessageBox::warning(this, tr("Не задан API-ключ"), tr("Для выбранного профиля не указан API-ключ."));
            return;
        }
        const QList<QPair<QCheckBox *, AiReasoningEffort>> opts{
            {chkOff, AiReasoningEffort::Off},
            {chkLow, AiReasoningEffort::Low},
            {chkMed, AiReasoningEffort::Medium},
            {chkHigh, AiReasoningEffort::High}
        };
        for (const auto &op : opts) {
            if (op.first->isChecked()) {
                AiEvalRunConfig c = baseCfg;
                c.reasoningEffort = op.second;
                c.markAsBaseline = false;
                c.runTag = QStringLiteral("A/B %1").arg(AiLlmClient::reasoningEffortLabel(op.second));
                batch.append(c);
            }
        }
    } else {
        for (int i = 0; i < profList->count(); ++i) {
            auto *it = profList->item(i);
            if (it->checkState() != Qt::Checked) continue;
            const int idx = it->data(Qt::UserRole).toInt();
            if (idx < 0 || idx >= mAvailableProfiles.size()) continue;
            const auto &p = mAvailableProfiles[idx];
            if (!AiSettingsDialog::isProfileReadyForChat(p)) continue;
            AiEvalRunConfig c = baseCfg;
            c.profile = p;
            c.markAsBaseline = false;
            const bool isCli = AiLlmClient::isCliSubscriptionProvider(p.provider);
            c.runTag = isCli
                ? QStringLiteral("A/B [CLI] %1").arg(p.displayName)
                : QStringLiteral("A/B %1").arg(p.displayName);
            batch.append(c);
        }
    }

    if (batch.isEmpty()) {
        QMessageBox::information(this, tr("Пустой A/B пакет"), tr("Выберите хотя бы один вариант или готовый профиль для запуска."));
        return;
    }

    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (mTable->item(r, 0)->checkState() == Qt::Checked) {
            mTable->item(r, 3)->setText(tr("В очереди"));
        }
    }
    enqueueBatchConfigs(batch);
}

void AiEvalDialog::enqueueBatchConfigs(const QList<AiEvalRunConfig> &batch)
{
    if (batch.isEmpty()) return;
    mStopRequested = false;
    mBatchQueue = batch;
    mBatchTotal = batch.size();
    mBatchCompleted = 0;
    if (mLiveView) {
        mLiveView->clear();
        mLiveView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(isDarkTheme(), 9));
        appendHtmlAndScroll(
            mLiveView,
            QStringLiteral("<div style='font-weight:700; color:#2563eb; margin:2px 0 6px 0;'>"
                           "=== Старт пакета: %1 прогон(ов) ===</div>")
                .arg(mBatchTotal));
    }
    if (mLiveStreamBanner) mLiveStreamBanner->setVisible(false);
    startNextBatchItem();
}

void AiEvalDialog::startNextBatchItem()
{
    if (mStopRequested || mBatchQueue.isEmpty()) {
        mBatchQueue.clear();
        updateActionButtons();
        return;
    }
    const AiEvalRunConfig cfg = mBatchQueue.takeFirst();
    mLastSuite = AiEvalSuiteReport{};
    const int totalSteps = qMax(1, cfg.selectedCaseIds.size()) * qMax(1, cfg.repeatCount);
    mProgress->setRange(0, totalSteps);
    mProgress->setValue(0);
    mLiveKpiLabel->clear();

    appendHtmlAndScroll(
        mLiveView,
        QStringLiteral("<div style='padding:4px 8px; margin:4px 0; border-radius:4px; "
                       "background:%1; font-size:9pt;'><b>Запуск %2/%3:</b> модель <code>%4</code> "
                       "· reasoning=<code>%5</code> · повторов=%6</div>")
            .arg(isDarkTheme() ? QStringLiteral("#1e293b") : QStringLiteral("#eff6ff"))
            .arg(mBatchCompleted + 1).arg(mBatchTotal)
            .arg(cfg.profile.model.toHtmlEscaped(),
                 AiLlmClient::reasoningEffortLabel(cfg.reasoningEffort).toHtmlEscaped())
            .arg(qMax(1, cfg.repeatCount)));
    mEngine->startSuite(cfg);
    updateActionButtons();
}

void AiEvalDialog::onStopClicked()
{
    mStopRequested = true;
    mBatchQueue.clear();
    if (mLiveStreamBanner) mLiveStreamBanner->setVisible(false);
    mStatusLabel->setText(tr("Остановка диагностики..."));
    mEngine->stopSuite();
    updateActionButtons();
}

void AiEvalDialog::onCaseStarted(int index, int total, const QString &caseId, const QString &title)
{
    mLiveReasoningTail.clear();
    mLiveTextTail.clear();
    if (mLiveStreamBanner) mLiveStreamBanner->setVisible(false);

    const int row = mCaseIdToRow.value(caseId, -1);
    if (row >= 0) {
        mTable->item(row, 3)->setText(tr("⏳ Выполняется..."));
        mTable->selectRow(row);
    }
    mStatusLabel->setText(tr("Кейс %1/%2: %3").arg(index + 1).arg(total).arg(title));
    appendHtmlAndScroll(
        mLiveView,
        QStringLiteral("<div style='margin-top:8px; padding:5px 10px; border-left:3px solid #3b82f6; "
                       "background:%1; border-radius:4px;'><b>🚀 [%2/%3] %4</b> "
                       "<span style='color:#64748b; font-size:8.5pt;'>(%5)</span></div>")
            .arg(isDarkTheme() ? QStringLiteral("#162033") : QStringLiteral("#f1f5f9"))
            .arg(index + 1).arg(total)
            .arg(title.toHtmlEscaped(), caseId.toHtmlEscaped()));
}

void AiEvalDialog::onCaseStepProgress(int index, const QString &statusLine)
{
    Q_UNUSED(index);
    mStatusLabel->setText(statusLine);
}

void AiEvalDialog::onCaseStreamDelta(int index, const QString &chunk, bool isReasoning)
{
    Q_UNUSED(index);
    if (!mLiveStreamBanner || chunk.isEmpty()) return;
    if (isReasoning) {
        mLiveReasoningTail += chunk;
        const QString tail = mLiveReasoningTail.right(110).simplified();
        mLiveStreamBanner->setText(tr("💭 Размышляет (%1 симв.): …%2")
                                       .arg(mLiveReasoningTail.size()).arg(tail));
    } else {
        mLiveTextTail += chunk;
        const QString tail = mLiveTextTail.right(110).simplified();
        mLiveStreamBanner->setText(tr("✍️ Отвечает (%1 симв.): %2")
                                       .arg(mLiveTextTail.size()).arg(tail));
    }
    if (!mLiveStreamBanner->isVisible()) {
        mLiveStreamBanner->setVisible(true);
    }
}

void AiEvalDialog::onCaseToolExecuted(int index, const AiEvalToolTrace &toolTrace)
{
    Q_UNUSED(index);
    appendHtmlAndScroll(mLiveView, renderToolCardHtml(toolTrace, isDarkTheme(), /*fullDetails=*/false));
}

void AiEvalDialog::onCaseLlmTurnFinished(int index, const AiEvalLlmCallTrace &llmTrace, const QString &assistantText)
{
    Q_UNUSED(index);
    if (mLiveStreamBanner) mLiveStreamBanner->setVisible(false);
    mLiveReasoningTail.clear();
    mLiveTextTail.clear();

    const bool dark = isDarkTheme();
    if (llmTrace.reasoningChars > 0) {
        appendHtmlAndScroll(mLiveView, renderThinkingCardHtml(llmTrace, dark, 700));
    }
    if (!assistantText.trimmed().isEmpty()) {
        const QString mdHtml = AiTranscriptRenderer::formatMarkdownToHtml(assistantText, dark);
        appendHtmlAndScroll(
            mLiveView,
            QStringLiteral("<div style='margin:4px 0; padding:6px 10px; border-left:3px solid #6366f1; "
                           "background:%1; border-radius:6px;'>"
                           "<div style='font-size:8pt; color:#64748b; margin-bottom:2px;'>"
                           "<b>🤖 Ответ модели</b> (шаг %2 · TTFT %3)</div>%4</div>")
                .arg(dark ? QStringLiteral("#151924") : QStringLiteral("#ffffff"))
                .arg(llmTrace.stepIndex)
                .arg(llmTrace.ttftMs >= 0 ? QStringLiteral("%1 мс").arg(llmTrace.ttftMs) : QStringLiteral("—"),
                     mdHtml));
    }
}

void AiEvalDialog::onCaseFinished(int index, const AiEvalCaseReport &rep)
{
    if (mLiveStreamBanner) mLiveStreamBanner->setVisible(false);
    mLiveReasoningTail.clear();
    mLiveTextTail.clear();

    mProgress->setValue(index + 1);
    const int row = mCaseIdToRow.value(rep.caseId, -1);
    const QString statusStr = rep.skipped ? tr("⏭ Пропущен") : (rep.passed ? tr("✅ PASS") : tr("❌ FAIL"));
    if (row >= 0) {
        mTable->item(row, 3)->setText(statusStr);
        mTable->item(row, 4)->setText(QStringLiteral("%1/%2").arg(rep.checksPassed).arg(rep.checksTotal));
        mTable->item(row, 5)->setText(QStringLiteral("%1 ш. / %2 в. (ош:%3, н:%4)")
                                          .arg(rep.stepsCount).arg(rep.toolCallsCount)
                                          .arg(rep.toolErrorsCount).arg(rep.normalizedCallsCount));
        const QString ttftPart = (rep.avgTtftMs >= 0) ? QStringLiteral(" · %1мс").arg(rep.avgTtftMs) : QString();
        mTable->item(row, 6)->setText(QStringLiteral("%1 · %2 т/с%3")
                                          .arg(formatDurationSec(rep.elapsedMs),
                                               QString::number(rep.tokensPerSec, 'f', 1),
                                               ttftPart));
        const QString costPart = (rep.costUsd >= 0.0) ? QStringLiteral(" · $%1").arg(QString::number(rep.costUsd, 'f', 4)) : QString();
        mTable->item(row, 7)->setText(QStringLiteral("%1+%2%3")
                                          .arg(rep.promptTokens).arg(rep.completionTokens).arg(costPart));
    }

    const QString badgeCol = rep.skipped ? QStringLiteral("#64748b") : (rep.passed ? QStringLiteral("#15803d") : QStringLiteral("#dc2626"));
    QString summaryHtml = QStringLiteral(
        "<div style='margin:4px 0 8px 0; padding:5px 10px; border-radius:5px; "
        "border:1px solid %1; font-size:9pt;'>"
        "<b style='color:%1;'>%2</b> [%3/%4] · %5 (LLM %6 / инстр. %7) · вызовов: %8, ошибок: %9")
        .arg(badgeCol, statusStr)
        .arg(rep.checksPassed).arg(rep.checksTotal)
        .arg(formatDurationSec(rep.elapsedMs),
             formatDurationSec(rep.llmElapsedMs),
             formatDurationSec(rep.toolsElapsedMs))
        .arg(rep.toolCallsCount).arg(rep.toolErrorsCount);
    if (rep.reasoningLoopAborts > 0 || rep.loopBreakerBlocks > 0) {
        summaryHtml += tr(" · CoT-абортов:%1 LoopBlock:%2").arg(rep.reasoningLoopAborts).arg(rep.loopBreakerBlocks);
    }
    if (!rep.skipOrFatalError.isEmpty()) {
        summaryHtml += themed(QStringLiteral(" · <span style='color:#dc2626;'>%1</span>"), isDarkTheme()).arg(rep.skipOrFatalError.toHtmlEscaped());
    }
    for (const auto &chk : rep.checks) {
        if (!chk.passed) {
            summaryHtml += themed(QStringLiteral("<br><span style='color:#dc2626; font-size:8.5pt;'>❌ %1 (%2)</span>"), isDarkTheme())
                               .arg(chk.name.toHtmlEscaped(), chk.detail.toHtmlEscaped());
        }
    }
    summaryHtml += QStringLiteral("</div>");
    appendHtmlAndScroll(mLiveView, summaryHtml);
}

void AiEvalDialog::onSuiteFinished(const AiEvalSuiteReport &suite)
{
    mLastSuite = suite;
    ++mBatchCompleted;
    if (mLiveStreamBanner) mLiveStreamBanner->setVisible(false);

    const int evalCnt = qMax(0, suite.cases.size() - suite.skippedCases);
    const double pct = evalCnt > 0 ? (100.0 * suite.passedCases / evalCnt) : 0.0;
    mStatusLabel->setText(tr("Готово: %1/%2 (%3%) · Индекс: %4/100 · %5")
                              .arg(suite.passedCases).arg(evalCnt)
                              .arg(QString::number(pct, 'f', 1))
                              .arg(QString::number(suite.efficiencyIndex, 'f', 1))
                              .arg(QDir::toNativeSeparators(suite.markdownReportPath)));
    mLiveKpiLabel->setText(tr("Качество: <b>%1%</b> · Индекс: <b>%2</b> · %3 т/с · %4")
                               .arg(QString::number(suite.qualityScorePct, 'f', 1))
                               .arg(QString::number(suite.efficiencyIndex, 'f', 1))
                               .arg(QString::number(suite.avgTokensPerSec, 'f', 1))
                               .arg(formatDurationSec(suite.totalElapsedMs)));
    appendHtmlAndScroll(
        mLiveView,
        QStringLiteral("<div style='margin:6px 0; padding:6px 10px; border-radius:6px; "
                       "background:%1; border:1px solid #3b82f6; font-weight:600;'>"
                       "=== Завершено (%2/%3): пройдено %4/%5 (%6%), качество %7%, индекс %8/100, время %9 ==="
                       "</div>")
            .arg(isDarkTheme() ? QStringLiteral("#172554") : QStringLiteral("#eff6ff"))
            .arg(mBatchCompleted).arg(qMax(1, mBatchTotal))
            .arg(suite.passedCases).arg(evalCnt)
            .arg(QString::number(pct, 'f', 1),
                 QString::number(suite.qualityScorePct, 'f', 1),
                 QString::number(suite.efficiencyIndex, 'f', 1),
                 formatDurationSec(suite.totalElapsedMs)));

    reloadHistory();
    populateInspector(suite);

    if (!mStopRequested && !mBatchQueue.isEmpty()) {
        QTimer::singleShot(0, this, &AiEvalDialog::startNextBatchItem);
        return;
    }

    updateActionButtons();
}

void AiEvalDialog::onNewCustomCaseClicked()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Новый пользовательский тест-кейс"));
    dlg.resize(520, 480);
    auto *lay = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout();

    auto *idEdit = new QLineEdit(QStringLiteral("custom_%1").arg(QDateTime::currentDateTime().toString(QStringLiteral("MMdd_HHmmss"))), &dlg);
    auto *titleEdit = new QLineEdit(&dlg);
    titleEdit->setPlaceholderText(tr("Например: Чертёж ножа 1:1 ГОСТ"));
    auto *promptEdit = new QPlainTextEdit(&dlg);
    promptEdit->setPlaceholderText(tr("Промпт задания. Используйте {file0} для ссылки на прикреплённый файл..."));
    promptEdit->setMaximumHeight(95);

    auto *attachRow = new QHBoxLayout();
    auto *attachEdit = new QLineEdit(&dlg);
    attachEdit->setPlaceholderText(tr("Необязательный исходный файл..."));
    auto *browseBtn = new QPushButton(tr("Обзор…"), &dlg);
    connect(browseBtn, &QPushButton::clicked, &dlg, [&dlg, attachEdit]() {
        const QString p = QFileDialog::getOpenFileName(&dlg, tr("Выберите файл для кейса"));
        if (!p.isEmpty()) attachEdit->setText(QDir::toNativeSeparators(p));
    });
    attachRow->addWidget(attachEdit, 1);
    attachRow->addWidget(browseBtn);

    auto *extRow = new QHBoxLayout();
    auto *chkDwg = new QCheckBox(QStringLiteral(".dwg"), &dlg);
    auto *chkDocx = new QCheckBox(QStringLiteral(".docx"), &dlg);
    auto *chkXlsx = new QCheckBox(QStringLiteral(".xlsx"), &dlg);
    auto *chkPdf = new QCheckBox(QStringLiteral(".pdf"), &dlg);
    extRow->addWidget(chkDwg);
    extRow->addWidget(chkDocx);
    extRow->addWidget(chkXlsx);
    extRow->addWidget(chkPdf);
    extRow->addStretch(1);

    auto *minDwgSpin = new QSpinBox(&dlg);
    minDwgSpin->setRange(0, 100);
    auto *maxRebuildSpin = new QSpinBox(&dlg);
    maxRebuildSpin->setRange(0, 10);
    auto *reqSubEdit = new QLineEdit(&dlg);
    reqSubEdit->setPlaceholderText(tr("через запятую, напр.: 240, ГОСТ"));
    auto *forbSubEdit = new QLineEdit(&dlg);
    forbSubEdit->setPlaceholderText(tr("через запятую"));
    auto *reqToolsEdit = new QLineEdit(&dlg);
    reqToolsEdit->setPlaceholderText(tr("напр.: build_dwg_drawing, calculate_engineering"));

    form->addRow(tr("ID кейса:"), idEdit);
    form->addRow(tr("Название:"), titleEdit);
    form->addRow(tr("Задание (промпт):"), promptEdit);
    form->addRow(tr("Вложение:"), attachRow);
    form->addRow(tr("Ожидаемые файлы:"), extRow);
    form->addRow(tr("Мин. DWG quality (0=выкл):"), minDwgSpin);
    form->addRow(tr("Макс. сборок DWG (0=выкл):"), maxRebuildSpin);
    form->addRow(tr("Обязательный текст в ответе:"), reqSubEdit);
    form->addRow(tr("Запрещённый текст:"), forbSubEdit);
    form->addRow(tr("Обязательные инструменты:"), reqToolsEdit);
    lay->addLayout(form);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);

    if (dlg.exec() != QDialog::Accepted) return;

    AiEvalCustomCaseSpec cs;
    cs.id = idEdit->text().trimmed();
    cs.title = titleEdit->text().trimmed().isEmpty() ? cs.id : titleEdit->text().trimmed();
    cs.category = QStringLiteral("Пользовательский");
    const QString prTxt = promptEdit->toPlainText().trimmed();
    if (!prTxt.isEmpty()) cs.prompts << prTxt;
    cs.description = prTxt.left(180);
    if (!attachEdit->text().trimmed().isEmpty()) cs.attachFiles << attachEdit->text().trimmed();
    cs.expectDwg = chkDwg->isChecked();
    cs.expectDocx = chkDocx->isChecked();
    cs.expectXlsx = chkXlsx->isChecked();
    cs.expectPdf = chkPdf->isChecked();
    cs.minDwgQualityScore = minDwgSpin->value();
    cs.maxDwgRebuilds = maxRebuildSpin->value();
    cs.requiredAnswerSubstrings = splitNonEmptyItems(reqSubEdit->text());
    cs.forbiddenAnswerSubstrings = splitNonEmptyItems(forbSubEdit->text());
    cs.requiredTools = splitNonEmptyItems(reqToolsEdit->text());

    QString err;
    if (!AiEvalStore::saveCustomCase(cs, effectiveCustomCasesDir(), nullptr, &err)) {
        QMessageBox::warning(this, tr("Ошибка сохранения кейса"), err);
        return;
    }
    reloadCasesTable();
    const int row = mCaseIdToRow.value(cs.id, -1);
    if (row >= 0) {
        mTable->item(row, 0)->setCheckState(Qt::Checked);
        mTable->selectRow(row);
    }
}

void AiEvalDialog::onDeleteCustomCaseClicked()
{
    if (!mTable || mTable->currentRow() < 0) return;
    auto *it = mTable->item(mTable->currentRow(), 0);
    if (!it || !it->data(Qt::UserRole + 1).toBool()) return;

    const QString cid = it->data(Qt::UserRole).toString();
    if (QMessageBox::question(this, tr("Удалить пользовательский кейс?"),
                              tr("Удалить кейс «%1» (%2)?").arg(it->text(), cid)) != QMessageBox::Yes) {
        return;
    }
    AiEvalStore::deleteCustomCase(cid, effectiveCustomCasesDir());
    reloadCasesTable();
}

void AiEvalDialog::reloadHistory()
{
    const QString dir = effectiveReportsDir();
    const QString prevBaseRunId = mBaselineCombo ? mBaselineCombo->currentData().toString() : QString();
    QString prevHistRunId;
    if (mHistoryTable && mHistoryTable->currentRow() >= 0 && mHistoryTable->currentRow() < mHistoryEntries.size()) {
        prevHistRunId = mHistoryEntries[mHistoryTable->currentRow()].runId;
    }

    mHistoryEntries = AiEvalStore::listRuns(dir);

    if (mBaselineCombo) {
        const QSignalBlocker blk(mBaselineCombo);
        mBaselineCombo->clear();
        int firstMarkedIdx = -1;
        for (int i = 0; i < mHistoryEntries.size(); ++i) {
            const auto &e = mHistoryEntries[i];
            const QString tag = e.isBaseline
                ? QStringLiteral("⭐ %1 · %2").arg(e.baselineLabel.isEmpty() ? e.modelName : e.baselineLabel, e.finishedAt.left(16))
                : QStringLiteral("%1 · %2 (%3%)").arg(e.modelName, e.finishedAt.left(16)).arg(QString::number(e.passRatePct, 'f', 0));
            mBaselineCombo->addItem(tag, e.runId);
            if (e.isBaseline && firstMarkedIdx < 0) firstMarkedIdx = i;
        }
        int selBaseIdx = !prevBaseRunId.isEmpty() ? mBaselineCombo->findData(prevBaseRunId) : -1;
        if (selBaseIdx < 0) selBaseIdx = firstMarkedIdx;
        if (selBaseIdx < 0 && mBaselineCombo->count() > 0) selBaseIdx = 0;
        if (selBaseIdx >= 0) mBaselineCombo->setCurrentIndex(selBaseIdx);
    }

    if (mHistoryTable) {
        const QSignalBlocker blk(mHistoryTable);
        mHistoryTable->setRowCount(mHistoryEntries.size());
        int selRow = -1;
        for (int i = 0; i < mHistoryEntries.size(); ++i) {
            const auto &e = mHistoryEntries[i];
            const int evalCnt = qMax(0, e.totalCases - e.skippedCases);
            const QString markStr = e.isBaseline
                ? (QStringLiteral("⭐ ") + (e.baselineLabel.isEmpty() ? tr("База") : e.baselineLabel))
                : (e.runTag.isEmpty() ? QStringLiteral("—") : e.runTag);

            auto *dtItem = new QTableWidgetItem(e.finishedAt.left(19));
            dtItem->setData(Qt::UserRole, e.jsonPath);
            dtItem->setData(Qt::UserRole + 1, e.runId);
            dtItem->setToolTip(e.runId);
            mHistoryTable->setItem(i, 0, dtItem);

            auto *markItem = new QTableWidgetItem(markStr);
            markItem->setToolTip(markStr);
            mHistoryTable->setItem(i, 1, markItem);

            auto *modelItem = new QTableWidgetItem(e.modelName);
            modelItem->setToolTip(QStringLiteral("%1 (%2)").arg(e.modelName, e.providerName));
            mHistoryTable->setItem(i, 2, modelItem);

            mHistoryTable->setItem(i, 3, new QTableWidgetItem(QStringLiteral("%1/%2/%3")
                                                                 .arg(e.toolScope,
                                                                      e.compactTools ? QStringLiteral("cmp") : QStringLiteral("full"),
                                                                      e.reasoningEffort)));
            mHistoryTable->setItem(i, 4, new QTableWidgetItem(QStringLiteral("%1/%2 (%3%)")
                                                                 .arg(e.passedCases).arg(evalCnt)
                                                                 .arg(QString::number(e.passRatePct, 'f', 1))));
            mHistoryTable->setItem(i, 5, new QTableWidgetItem(QStringLiteral("%1%").arg(QString::number(e.qualityScorePct, 'f', 1))));
            mHistoryTable->setItem(i, 6, new QTableWidgetItem(QString::number(e.efficiencyIndex, 'f', 1)));
            mHistoryTable->setItem(i, 7, new QTableWidgetItem(QStringLiteral("%1 (%2/%3)")
                                                                 .arg(formatDurationSec(e.totalElapsedMs),
                                                                      formatDurationSec(e.totalLlmElapsedMs),
                                                                      formatDurationSec(e.totalToolsElapsedMs))));
            mHistoryTable->setItem(i, 8, new QTableWidgetItem(QStringLiteral("%1 т/с · %2")
                                                                 .arg(QString::number(e.avgTokensPerSec, 'f', 1),
                                                                      e.avgTtftMs >= 0 ? QStringLiteral("%1мс").arg(e.avgTtftMs) : QStringLiteral("—"))));
            const double cachePct = (e.totalPromptTokens > 0) ? (100.0 * e.totalCachedTokens / e.totalPromptTokens) : 0.0;
            mHistoryTable->setItem(i, 9, new QTableWidgetItem(QStringLiteral("%1+%2 (к:%3%)")
                                                                 .arg(e.totalPromptTokens).arg(e.totalCompletionTokens)
                                                                 .arg(QString::number(cachePct, 'f', 0))));
            mHistoryTable->setItem(i, 10, new QTableWidgetItem(e.totalCostUsd >= 0.0
                                                                  ? QStringLiteral("$%1").arg(QString::number(e.totalCostUsd, 'f', 4))
                                                                  : QStringLiteral("—")));

            if (!prevHistRunId.isEmpty() && e.runId == prevHistRunId) selRow = i;
        }
        if (selRow < 0 && mHistoryTable->rowCount() > 0) selRow = 0;
        if (selRow >= 0) mHistoryTable->selectRow(selRow);
    }

    refreshComparisonView();
    updateActionButtons();
}

bool AiEvalDialog::selectBaselineByRunId(const QString &runId)
{
    if (!mBaselineCombo) return false;
    const int idx = mBaselineCombo->findData(runId);
    if (idx < 0) return false;
    mBaselineCombo->setCurrentIndex(idx);
    refreshComparisonView();
    return true;
}

void AiEvalDialog::onHistorySelectionChanged()
{
    refreshComparisonView();
    updateActionButtons();
}

void AiEvalDialog::onBaselineComboChanged()
{
    refreshComparisonView();
}

void AiEvalDialog::refreshComparisonView()
{
    mHasLastComparison = false;
    mLastComparison = AiEvalBaselineComparison{};
    mLastCompareCandidate = AiEvalSuiteReport{};
    mLastCompareBaseline = AiEvalSuiteReport{};
    if (!mCompareTable || !mCompareSummaryLabel) return;
    mCompareTable->setRowCount(0);

    if (!mHistoryTable || mHistoryTable->currentRow() < 0 || mHistoryTable->currentRow() >= mHistoryEntries.size()) {
        mCompareSummaryLabel->setText(tr("Нет выбранного прогона для сравнения."));
        updateComparisonVisualPreview();
        updateActionButtons();
        return;
    }
    const int baseIdx = mBaselineCombo ? mBaselineCombo->currentIndex() : -1;
    if (baseIdx < 0 || baseIdx >= mHistoryEntries.size()) {
        mCompareSummaryLabel->setText(tr("Выберите базу сравнения в списке выше."));
        updateComparisonVisualPreview();
        updateActionButtons();
        return;
    }

    const auto &candEntry = mHistoryEntries[mHistoryTable->currentRow()];
    const auto &baseEntry = mHistoryEntries[baseIdx];
    if (mToggleBaselineBtn) {
        mToggleBaselineBtn->setText(candEntry.isBaseline ? tr("☆ Снять закрепление") : tr("⭐ Закрепить базу"));
    }

    AiEvalSuiteReport candRep, baseRep;
    QString err;
    if (!AiEvalStore::loadRun(candEntry.jsonPath, candRep, &err) ||
        !AiEvalStore::loadRun(baseEntry.jsonPath, baseRep, &err)) {
        mCompareSummaryLabel->setText(tr("Ошибка загрузки отчёта: %1").arg(err));
        updateComparisonVisualPreview();
        updateActionButtons();
        return;
    }

    mLastComparison = AiEvalStore::compareAgainstBaseline(candRep, baseRep);
    mLastCompareCandidate = candRep;
    mLastCompareBaseline = baseRep;
    mHasLastComparison = true;

    mCompareSummaryLabel->setText(
        tr("<b>Сравнение A vs B:</b> <code>%1</code> vs ⭐ <b>%2</b> · Общих кейсов: <b>%3</b> · "
           "Pass Δ: <b>%4</b> · Качество Δ: <b>%5</b> · Индекс Δ: <b>%6</b> · Скорость: <b>%7×</b> · "
           "Улучшений: <b>+%8</b> · Регрессий: <b>-%9</b>")
            .arg(mLastComparison.candidateModel.toHtmlEscaped(),
                 mLastComparison.baselineLabel.toHtmlEscaped())
            .arg(mLastComparison.commonCasesCount)
            .arg(formatSignedDouble(mLastComparison.deltaPassRatePct, 1, QStringLiteral("%")),
                 formatSignedDouble(mLastComparison.deltaQualityPct, 1, QStringLiteral("%")),
                 formatSignedDouble(mLastComparison.deltaEfficiencyIndex, 1),
                 QString::number(mLastComparison.speedRatioVsBaseline, 'f', 2))
            .arg(mLastComparison.improvementsCount)
            .arg(mLastComparison.regressionsCount));

    auto hasPngArtifactForCase = [](const AiEvalSuiteReport &rep, const QString &caseId) {
        for (const auto &c : rep.cases) {
            if (c.caseId == caseId && !collectPngArtifacts(c).isEmpty()) {
                return true;
            }
        }
        return false;
    };

    struct CandOnlyRow {
        QString caseId;
        QString title;
        QString category;
        bool skipped = false;
        bool passed = false;
        double checkPct = 0.0;
        qint64 elapsedMs = 0;
        int steps = 0;
        qint64 tokens = 0;
    };
    QSet<QString> commonCaseIds;
    for (const auto &d : mLastComparison.caseDeltas) {
        commonCaseIds.insert(d.caseId);
    }
    QList<CandOnlyRow> candOnlyRows;
    QSet<QString> seenCandOnly;
    for (const auto &c : candRep.cases) {
        if (commonCaseIds.contains(c.caseId) || seenCandOnly.contains(c.caseId)) continue;
        seenCandOnly.insert(c.caseId);
        CandOnlyRow row;
        row.caseId = c.caseId;
        row.title = c.title.isEmpty() ? c.caseId : c.title;
        row.category = c.category;
        row.skipped = c.skipped;
        row.passed = c.passed;
        row.checkPct = c.checksTotal > 0 ? (100.0 * c.checksPassed / c.checksTotal) : (c.passed ? 100.0 : 0.0);
        row.elapsedMs = c.elapsedMs;
        row.steps = c.stepsCount;
        row.tokens = qint64(c.promptTokens) + qint64(c.completionTokens);
        candOnlyRows.append(row);
    }
    if (mLastComparison.commonCasesCount == 0 && !candOnlyRows.isEmpty()) {
        mCompareSummaryLabel->setText(
            mCompareSummaryLabel->text() +
            tr(" <i>(нет общих кейсов с выбранной базой — показаны все %1 кейсов выбранного прогона)</i>")
                .arg(candOnlyRows.size()));
    }

    const QSignalBlocker blk(mCompareTable);
    mCompareTable->setRowCount(mLastComparison.caseDeltas.size() + candOnlyRows.size());
    int initialVisualRow = -1;
    for (int i = 0; i < mLastComparison.caseDeltas.size(); ++i) {
        const auto &d = mLastComparison.caseDeltas[i];
        const QString deltaStr = d.isRegression
            ? tr("🔻 РЕГРЕСС")
            : (d.isImprovement ? tr("🔺 УЛУЧШ.") : (d.candidatePassed ? tr("✅ ОК") : tr("❌ FAIL")));

        auto *caseItem = new QTableWidgetItem(d.title.isEmpty() ? d.caseId : d.title);
        caseItem->setData(Qt::UserRole, d.caseId);
        caseItem->setToolTip(d.caseId);
        mCompareTable->setItem(i, 0, caseItem);
        mCompareTable->setItem(i, 1, new QTableWidgetItem(d.category));
        mCompareTable->setItem(i, 2, new QTableWidgetItem(QStringLiteral("%1 (%2%)")
                                                              .arg(d.candidatePassed ? tr("PASS") : tr("FAIL"))
                                                              .arg(QString::number(d.candidateCheckPct, 'f', 0))));
        mCompareTable->setItem(i, 3, new QTableWidgetItem(QStringLiteral("%1 (%2%)")
                                                              .arg(d.baselinePassed ? tr("PASS") : tr("FAIL"))
                                                              .arg(QString::number(d.baselineCheckPct, 'f', 0))));
        mCompareTable->setItem(i, 4, new QTableWidgetItem(deltaStr));
        mCompareTable->setItem(i, 5, new QTableWidgetItem(QStringLiteral("%1 / %2")
                                                              .arg(formatDurationSec(d.candidateElapsedMs),
                                                                   formatDurationSec(d.baselineElapsedMs))));
        mCompareTable->setItem(i, 6, new QTableWidgetItem(d.speedRatio > 0.0
                                                              ? QStringLiteral("%1×").arg(QString::number(d.speedRatio, 'f', 2))
                                                              : QStringLiteral("—")));
        mCompareTable->setItem(i, 7, new QTableWidgetItem(QStringLiteral("%1 / %2").arg(d.candidateSteps).arg(d.baselineSteps)));
        mCompareTable->setItem(i, 8, new QTableWidgetItem(QStringLiteral("%1 / %2").arg(d.candidateTokens).arg(d.baselineTokens)));

        if (initialVisualRow < 0 &&
            (hasPngArtifactForCase(candRep, d.caseId) || hasPngArtifactForCase(baseRep, d.caseId))) {
            initialVisualRow = i;
        }
    }
    const int baseOffset = mLastComparison.caseDeltas.size();
    for (int j = 0; j < candOnlyRows.size(); ++j) {
        const int row = baseOffset + j;
        const auto &r = candOnlyRows[j];
        const QString statusStr = r.skipped
            ? tr("SKIP")
            : QStringLiteral("%1 (%2%)").arg(r.passed ? tr("PASS") : tr("FAIL"))
                                        .arg(QString::number(r.checkPct, 'f', 0));
        const QString deltaStr = r.skipped
            ? tr("⏭ SKIP")
            : (r.passed ? tr("🆕 нет в базе · ✅") : tr("🆕 нет в базе · ❌"));

        auto *caseItem = new QTableWidgetItem(r.title);
        caseItem->setData(Qt::UserRole, r.caseId);
        caseItem->setToolTip(r.caseId);
        mCompareTable->setItem(row, 0, caseItem);
        mCompareTable->setItem(row, 1, new QTableWidgetItem(r.category));
        mCompareTable->setItem(row, 2, new QTableWidgetItem(statusStr));
        mCompareTable->setItem(row, 3, new QTableWidgetItem(QStringLiteral("—")));
        mCompareTable->setItem(row, 4, new QTableWidgetItem(deltaStr));
        mCompareTable->setItem(row, 5, new QTableWidgetItem(QStringLiteral("%1 / —").arg(formatDurationSec(r.elapsedMs))));
        mCompareTable->setItem(row, 6, new QTableWidgetItem(QStringLiteral("—")));
        mCompareTable->setItem(row, 7, new QTableWidgetItem(QStringLiteral("%1 / —").arg(r.steps)));
        mCompareTable->setItem(row, 8, new QTableWidgetItem(QStringLiteral("%1 / —").arg(r.tokens)));

        if (initialVisualRow < 0 && hasPngArtifactForCase(candRep, r.caseId)) {
            initialVisualRow = row;
        }
    }
    if (mCompareTable->rowCount() > 0) {
        mCompareTable->selectRow(initialVisualRow >= 0 ? initialVisualRow : 0);
    }
    updateComparisonVisualPreview();
    updateActionButtons();
}

void AiEvalDialog::updateComparisonVisualPreview()
{
    mCompareVisualPngPaths.clear();
    mLastCompareVisualPairs = 0;
    mLastCompareVisualDiffPct = -1.0;

    if (!mCompareVisualView) return;
    const bool dark = isDarkTheme();
    mCompareVisualView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(dark, 9));
    const QString mutedCol = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");
    const QString borderCol = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString cardBg = dark ? QStringLiteral("#161b26") : QStringLiteral("#f8fafc");

    if (!mHasLastComparison || !mCompareTable || mCompareTable->rowCount() == 0) {
        if (mCompareVisualHeader) {
            mCompareVisualHeader->setText(tr("<b>Визуальное сравнение PNG (База A vs Выбранный B):</b>"));
        }
        mCompareVisualView->setHtml(
            QStringLiteral("<div style='color:%1; padding:6px;'>%2</div>")
                .arg(mutedCol, tr("Выберите прогон и базу для визуального A/B-сравнения PNG-рендеров.")));
        return;
    }

    int row = mCompareTable->currentRow();
    if (row < 0 || row >= mCompareTable->rowCount()) row = 0;
    QTableWidgetItem *caseItem = mCompareTable->item(row, 0);
    const QString caseId = caseItem ? caseItem->data(Qt::UserRole).toString() : QString();
    const QString caseTitle = caseItem ? caseItem->text() : caseId;

    auto findCase = [](const AiEvalSuiteReport &rep, const QString &cid) -> const AiEvalCaseReport * {
        for (const auto &c : rep.cases) {
            if (c.caseId == cid) return &c;
        }
        return nullptr;
    };
    const AiEvalCaseReport *baseCase = findCase(mLastCompareBaseline, caseId);
    const AiEvalCaseReport *candCase = findCase(mLastCompareCandidate, caseId);

    const QString baseLabel = mLastComparison.baselineLabel.trimmed().isEmpty()
        ? mLastComparison.baselineModel
        : mLastComparison.baselineLabel;
    const QString candLabel = mLastComparison.candidateModel;

    const QStringList basePngs = baseCase ? collectPngArtifacts(*baseCase) : QStringList();
    const QStringList candPngs = candCase ? collectPngArtifacts(*candCase) : QStringList();

    if (mCompareVisualHeader) {
        mCompareVisualHeader->setText(
            tr("<b>Визуальное сравнение PNG:</b> <code>%1</code> (⭐ %2 vs %3)")
                .arg(caseId.toHtmlEscaped(), baseLabel.toHtmlEscaped(), candLabel.toHtmlEscaped()));
    }

    if (basePngs.isEmpty() && candPngs.isEmpty()) {
        QStringList otherCasesWithPng;
        for (int r = 0; r < mCompareTable->rowCount(); ++r) {
            const QString oid = mCompareTable->item(r, 0)->data(Qt::UserRole).toString();
            const AiEvalCaseReport *ob = findCase(mLastCompareBaseline, oid);
            const AiEvalCaseReport *oc = findCase(mLastCompareCandidate, oid);
            if ((ob && !collectPngArtifacts(*ob).isEmpty()) || (oc && !collectPngArtifacts(*oc).isEmpty())) {
                otherCasesWithPng << oid;
            }
        }
        QString extraHtml;
        if (!otherCasesWithPng.isEmpty()) {
            extraHtml = QStringLiteral("<br><span style='color:%1;'>%2 <code>%3</code></span>")
                            .arg(mutedCol,
                                 tr("Кейсы с PNG-рендерами в текущем сравнении:"),
                                 otherCasesWithPng.join(QStringLiteral(", ")).toHtmlEscaped());
        }
        mCompareVisualView->setHtml(
            QStringLiteral("<div style='color:%1; padding:6px;'>%2%3</div>")
                .arg(mutedCol,
                     tr("Для кейса «%1» нет PNG-артефактов ни в базе, ни в выбранном прогоне.").arg(caseTitle.toHtmlEscaped()),
                     extraHtml));
        return;
    }

    const QList<PngComparePair> pairs = pairPngArtifacts(basePngs, candPngs);

    auto renderSideCell = [&](const QString &path, QImage &imgOut, bool &validOut) -> QString {
        validOut = false;
        imgOut = QImage();
        if (path.isEmpty()) {
            return QStringLiteral("<div style='color:%1; padding:8px;'>— (нет PNG-рендера)</div>").arg(mutedCol);
        }
        const QFileInfo fi(path);
        const QString fname = fi.fileName().isEmpty() ? path : fi.fileName();
        if (!fi.exists() || !imgOut.load(path) || imgOut.isNull()) {
            return themed(QStringLiteral(
                "<div style='color:#dc2626; padding:6px;'>⚠️ PNG недоступен/повреждён: <code>%1</code></div>"), dark)
                .arg(fname.toHtmlEscaped());
        }
        validOut = true;
        const int linkIdx = mCompareVisualPngPaths.size();
        mCompareVisualPngPaths.append(path);
        const QString dataUri = AiTranscriptRenderer::makeThumbnailDataUri(path, 300, 210);
        const QString imgHtml = dataUri.isEmpty()
            ? QString()
            : QStringLiteral("<a href='eval-compare-png://%1'><img src='%2' style='border:1px solid %3; border-radius:4px;'/></a><br>")
                  .arg(linkIdx).arg(dataUri, borderCol);
        return QStringLiteral(
            "%1<span style='font-size:8pt; color:%2;'><code>%3</code> (%4×%5)</span>")
            .arg(imgHtml, mutedCol, fname.toHtmlEscaped())
            .arg(imgOut.width())
            .arg(imgOut.height());
    };

    QString html = QStringLiteral("<div style='font-size:8.5pt;'>");
    for (int pi = 0; pi < pairs.size(); ++pi) {
        const auto &pair = pairs[pi];
        QImage baseImg, candImg;
        bool baseValid = false;
        bool candValid = false;
        const QString baseCell = renderSideCell(pair.basePath, baseImg, baseValid);
        const QString candCell = renderSideCell(pair.candPath, candImg, candValid);

        if (baseValid || candValid) {
            ++mLastCompareVisualPairs;
        }

        QString diffBadge;
        if (baseValid && candValid) {
            const double diffPct = computePngDiffMetrics(baseImg, candImg);
            if (mLastCompareVisualDiffPct < 0.0) {
                mLastCompareVisualDiffPct = diffPct;
            }
            if (diffPct <= 0.001) {
                diffBadge = themed(QStringLiteral(
                    "<span style='color:#16a34a; font-weight:700;'>✅ Идентичны (0.0%)</span>"), dark);
            } else {
                diffBadge = themed(QStringLiteral(
                    "<span style='color:#d97706; font-weight:700;'>Δ отличий: %1% пикселей</span> · "
                    "<span style='color:%2;'>%3×%4 vs %5×%6</span>"), dark)
                    .arg(QString::number(diffPct, 'f', 1), mutedCol)
                    .arg(baseImg.width()).arg(baseImg.height())
                    .arg(candImg.width()).arg(candImg.height());
            }
        } else {
            diffBadge = QStringLiteral("<span style='color:%1;'>Неполная пара рендеров</span>").arg(mutedCol);
        }

        html += QStringLiteral(
            "<div style='margin-bottom:8px; padding:6px; border:1px solid %1; background:%2; border-radius:6px;'>"
            "<div style='margin-bottom:4px;'><b>Ракурс #%3</b> · %4</div>"
            "<table style='width:100%%; border-collapse:collapse;'>"
            "<tr>"
            "<th style='width:50%%; text-align:left; padding:3px; border-bottom:1px solid %1; font-size:8pt;'>⭐ База A (%5)</th>"
            "<th style='width:50%%; text-align:left; padding:3px; border-bottom:1px solid %1; font-size:8pt;'>Выбранный B (%6)</th>"
            "</tr>"
            "<tr>"
            "<td style='vertical-align:top; padding:4px; text-align:center;'>%7</td>"
            "<td style='vertical-align:top; padding:4px; text-align:center;'>%8</td>"
            "</tr>"
            "</table></div>")
            .arg(borderCol, cardBg)
            .arg(pi + 1)
            .arg(diffBadge,
                 baseLabel.toHtmlEscaped(),
                 candLabel.toHtmlEscaped(),
                 baseCell,
                 candCell);
    }
    html += QStringLiteral("</div>");
    mCompareVisualView->setHtml(html);
}

void AiEvalDialog::onCompareVisualAnchorClicked(const QUrl &url)
{
    if (url.scheme() == QLatin1String("eval-compare-png")) {
        bool ok = false;
        const int idx = url.host().isEmpty()
            ? url.path().mid(1).toInt(&ok)
            : url.host().toInt(&ok);
        if (ok && idx >= 0 && idx < mCompareVisualPngPaths.size()) {
            const QString p = mCompareVisualPngPaths.at(idx);
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                AiImageViewerDialog::showSingleImage(p, QFileInfo(p).fileName(), isDarkTheme(), this);
            }
        }
    }
}

void AiEvalDialog::onToggleBaselineClicked()
{
    if (!mHistoryTable || mHistoryTable->currentRow() < 0 || mHistoryTable->currentRow() >= mHistoryEntries.size()) return;
    const auto &e = mHistoryEntries[mHistoryTable->currentRow()];
    const bool newFlag = !e.isBaseline;
    QString label = e.baselineLabel;
    if (newFlag) {
        bool ok = false;
        label = QInputDialog::getText(
            this,
            tr("Метка базы сравнения"),
            tr("Название для закреплённой базы (например, «До OPT01» или «Claude 3.7 база»):"),
            QLineEdit::Normal,
            e.baselineLabel.isEmpty() ? e.modelName : e.baselineLabel,
            &ok).trimmed();
        if (!ok) return;
        if (label.isEmpty()) label = e.modelName;
    }

    QString err;
    if (!AiEvalStore::setRunBaseline(e.jsonPath, newFlag, label, &err)) {
        QMessageBox::warning(this, tr("Ошибка обновления базы"), err);
        return;
    }
    reloadHistory();
}

void AiEvalDialog::onImportBaselineClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Импортировать JSON-отчёт в историю (как базу ⭐)"), effectiveReportsDir(), tr("JSON отчёты (*.json)"));
    if (path.isEmpty()) return;

    AiEvalSuiteReport rep;
    QString err;
    if (!AiEvalStore::loadRun(path, rep, &err)) {
        QMessageBox::warning(this, tr("Ошибка чтения отчёта"), err);
        return;
    }
    bool ok = false;
    const QString label = QInputDialog::getText(
        this,
        tr("Метка импортированного прогона"),
        tr("Укажите понятную метку для сравнения A vs B:"),
        QLineEdit::Normal,
        rep.baselineLabel.isEmpty() ? rep.modelName : rep.baselineLabel,
        &ok).trimmed();
    if (!ok) return;
    rep.isBaseline = true;
    rep.baselineLabel = label.isEmpty() ? rep.modelName : label;
    if (!AiEvalStore::saveRun(rep, effectiveReportsDir(), &err)) {
        QMessageBox::warning(this, tr("Ошибка импорта прогона"), err);
        return;
    }
    reloadHistory();
}

void AiEvalDialog::onExportCsvClicked()
{
    if (mHistoryEntries.isEmpty()) return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Экспорт истории прогонов в CSV"),
        QDir(effectiveReportsDir()).filePath(QStringLiteral("eval_history.csv")),
        tr("CSV файлы (*.csv)"));
    if (path.isEmpty()) return;

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("Ошибка записи"), tr("Не удалось открыть файл %1").arg(path));
        return;
    }
    f.write(AiEvalStore::exportRunsCsv(mHistoryEntries).toUtf8());
}

void AiEvalDialog::onExportCompareMdClicked()
{
    if (!mHasLastComparison) return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Сохранить сравнение A vs B (.md)"),
        QDir(effectiveReportsDir()).filePath(QStringLiteral("baseline_comparison.md")),
        tr("Markdown (*.md)"));
    if (path.isEmpty()) return;

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("Ошибка записи"), tr("Не удалось открыть файл %1").arg(path));
        return;
    }
    f.write(AiEvalStore::renderBaselineComparisonMarkdown(mLastComparison).toUtf8());
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void AiEvalDialog::onInspectSelectedRunClicked()
{
    if (!mHistoryTable || mHistoryTable->currentRow() < 0 || mHistoryTable->currentRow() >= mHistoryEntries.size()) return;
    const QString jsonPath = mHistoryEntries[mHistoryTable->currentRow()].jsonPath;
    if (inspectRunByJsonPath(jsonPath) && mTabs) {
        mTabs->setCurrentIndex(2);
    }
}

bool AiEvalDialog::inspectRunByJsonPath(const QString &jsonPath)
{
    AiEvalSuiteReport rep;
    QString err;
    if (!AiEvalStore::loadRun(jsonPath, rep, &err)) {
        return false;
    }
    mInspectedJsonPath = QDir::cleanPath(jsonPath);
    populateInspector(rep);
    return true;
}

bool AiEvalDialog::deleteRunByJsonPath(const QString &jsonPath, QString *errOut)
{
    const QString cleanTarget = QDir::cleanPath(jsonPath);
    if (!AiEvalStore::deleteRun(jsonPath, effectiveReportsDir(), errOut)) {
        return false;
    }
    if (!mInspectedJsonPath.isEmpty() &&
        QDir::cleanPath(mInspectedJsonPath).compare(cleanTarget, Qt::CaseInsensitive) == 0) {
        mInspectedJsonPath.clear();
        mInspectedSuite = AiEvalSuiteReport{};
        if (mInspectorHeaderLabel) mInspectorHeaderLabel->setText(tr("Откройте прогон на вкладке «История и сравнения»."));
        if (mInspectorCaseList) mInspectorCaseList->clear();
        if (mInspectorDialogView) mInspectorDialogView->clear();
        if (mInspectorRawView) mInspectorRawView->clear();
        if (mInspectorArtifactsList) mInspectorArtifactsList->clear();
    }
    reloadHistory();
    return true;
}

void AiEvalDialog::onDeleteRunClicked()
{
    if (!mHistoryTable || mHistoryEntries.isEmpty()) return;
    QList<int> rows;
    if (mHistoryTable->selectionModel()) {
        for (const QModelIndex &mi : mHistoryTable->selectionModel()->selectedRows()) {
            const int r = mi.row();
            if (r >= 0 && r < mHistoryEntries.size() && !rows.contains(r)) {
                rows.append(r);
            }
        }
    }
    if (rows.isEmpty()) {
        const int cr = mHistoryTable->currentRow();
        if (cr >= 0 && cr < mHistoryEntries.size()) rows.append(cr);
    }
    if (rows.isEmpty()) return;

    const QString prompt = (rows.size() == 1)
        ? tr("Удалить прогон «%1 · %2» (%3) из истории и с диска?")
              .arg(mHistoryEntries[rows.first()].modelName,
                   mHistoryEntries[rows.first()].finishedAt,
                   mHistoryEntries[rows.first()].runId)
        : tr("Удалить выбранные прогоны (%1 шт.) из истории и с диска?").arg(rows.size());
    if (QMessageBox::question(this, tr("Удаление прогона"), prompt) != QMessageBox::Yes) {
        return;
    }

    QStringList targetPaths;
    targetPaths.reserve(rows.size());
    for (int r : rows) {
        targetPaths.append(mHistoryEntries[r].jsonPath);
    }
    QString err;
    for (const QString &jp : targetPaths) {
        if (!deleteRunByJsonPath(jp, &err)) {
            QMessageBox::warning(this, tr("Ошибка удаления"), err);
            break;
        }
    }
}

void AiEvalDialog::populateInspector(const AiEvalSuiteReport &suite, const QString &selectCaseId)
{
    mInspectedSuite = suite;
    if (!suite.jsonReportPath.trimmed().isEmpty()) {
        mInspectedJsonPath = QDir::cleanPath(suite.jsonReportPath);
    }
    if (!mInspectorHeaderLabel || !mInspectorCaseList) return;

    const int evalCnt = qMax(0, suite.cases.size() - suite.skippedCases);
    const double passPct = evalCnt > 0 ? (100.0 * suite.passedCases / evalCnt) : 0.0;
    const QString baseBadge = suite.isBaseline
        ? QStringLiteral(" · ⭐ <b>%1</b>").arg((suite.baselineLabel.isEmpty() ? suite.modelName : suite.baselineLabel).toHtmlEscaped())
        : QString();
    mInspectorHeaderLabel->setText(
        tr("<b>Прогон:</b> <code>%1</code> · Модель: <code>%2</code>%3 · Пройдено: <b>%4/%5 (%6%)</b> · Качество: <b>%7%</b> · Индекс: <b>%8</b>")
            .arg(suite.runId.toHtmlEscaped(), suite.modelName.toHtmlEscaped(), baseBadge)
            .arg(suite.passedCases).arg(evalCnt)
            .arg(QString::number(passPct, 'f', 1),
                 QString::number(suite.qualityScorePct, 'f', 1),
                 QString::number(suite.efficiencyIndex, 'f', 1)));

    const QSignalBlocker blk(mInspectorCaseList);
    mInspectorCaseList->clear();
    int selectRow = -1;
    for (int i = 0; i < suite.cases.size(); ++i) {
        const auto &c = suite.cases[i];
        const QString icon = c.skipped ? QStringLiteral("⏭") : (c.passed ? QStringLiteral("✅") : QStringLiteral("❌"));
        const QString repTag = (c.repeatTotal > 1) ? QStringLiteral(" #%1").arg(c.repeatIndex) : QString();
        const QString txt = QStringLiteral("%1 %2%3 [%4/%5 · %6]")
            .arg(icon, c.title.isEmpty() ? c.caseId : c.title, repTag)
            .arg(c.checksPassed).arg(c.checksTotal)
            .arg(formatDurationSec(c.elapsedMs));
        auto *item = new QListWidgetItem(txt, mInspectorCaseList);
        item->setData(Qt::UserRole, i);
        if (!selectCaseId.isEmpty() && c.caseId == selectCaseId && selectRow < 0) {
            selectRow = i;
        }
    }
    if (selectRow < 0 && mInspectorCaseList->count() > 0) selectRow = 0;
    if (selectRow >= 0) mInspectorCaseList->setCurrentRow(selectRow);
    onInspectorCaseSelectionChanged();
    updateActionButtons();
}

void AiEvalDialog::onInspectorCaseSelectionChanged()
{
    if (!mInspectorDialogView || !mInspectorRawView || !mInspectorArtifactsList) return;
    mInspectorDialogView->clear();
    mInspectorRawView->clear();
    mInspectorArtifactsList->clear();

    if (!mInspectorCaseList || !mInspectorCaseList->currentItem()) return;
    const int idx = mInspectorCaseList->currentItem()->data(Qt::UserRole).toInt();
    if (idx < 0 || idx >= mInspectedSuite.cases.size()) return;
    const auto &c = mInspectedSuite.cases[idx];
    const bool dark = isDarkTheme();

    // 1. Build structured plain-text view (for "Сырой трейс / JSON" & tests)
    QStringList rawLines;
    rawLines << QStringLiteral("%1 (%2) — %3 | %4/%5 проверок")
                    .arg(c.title, c.caseId,
                         c.skipped ? QStringLiteral("SKIP") : (c.passed ? QStringLiteral("PASS") : QStringLiteral("FAIL")))
                    .arg(c.checksPassed).arg(c.checksTotal);
    rawLines << QStringLiteral("Время: %1 (LLM: %2, Инструменты: %3) | TTFT: %4 | Скорость: %5 т/с")
                    .arg(formatDurationSec(c.elapsedMs),
                         formatDurationSec(c.llmElapsedMs),
                         formatDurationSec(c.toolsElapsedMs),
                         c.avgTtftMs >= 0 ? QStringLiteral("%1 мс").arg(c.avgTtftMs) : QStringLiteral("—"),
                         QString::number(c.tokensPerSec, 'f', 1));
    rawLines << QStringLiteral("Токены: in=%1 (cached=%2) / out=%3 | Рассуждения: %4 симв. | CoT-абортов=%5 | LoopBlock=%6 | DWG=%7 (кол:%8, сборок:%9)")
                    .arg(c.promptTokens).arg(c.cachedTokens).arg(c.completionTokens)
                    .arg(c.reasoningChars).arg(c.reasoningLoopAborts).arg(c.loopBreakerBlocks)
                    .arg(c.dwgQualityScore).arg(c.dwgPaperCollisions).arg(c.dwgRebuildCount);
    if (!c.skipOrFatalError.isEmpty()) {
        rawLines << QStringLiteral("Ошибка/причина: %1").arg(c.skipOrFatalError);
    }
    rawLines << QString();
    for (const auto &chk : c.checks) {
        rawLines << QStringLiteral("%1 %2 — %3")
                        .arg(chk.passed ? QStringLiteral("✅") : QStringLiteral("❌"), chk.name, chk.detail);
    }
    rawLines << QString();
    if (!c.llmTrace.isEmpty()) {
        rawLines << QStringLiteral("=== Шаги LLM (%1) ===").arg(c.llmTrace.size());
        for (const auto &lt : c.llmTrace) {
            rawLines << QStringLiteral("[Ход %1 / Шаг %2] %3 · latency=%4 мс · TTFT=%5 мс · tok=%6/%7 (cache=%8) · tools=%9%10")
                            .arg(lt.turnIndex).arg(lt.stepIndex)
                            .arg(lt.ok ? QStringLiteral("OK") : QStringLiteral("ERR"))
                            .arg(lt.latencyMs).arg(lt.ttftMs)
                            .arg(lt.promptTokens).arg(lt.completionTokens).arg(lt.cachedTokens)
                            .arg(lt.toolCallsReturned)
                            .arg(lt.reasoningLoopAborted ? QStringLiteral(" · CoT-ABORT: %1").arg(lt.loopAbortReason) : QString());
            if (!lt.reasoningSnippet.trimmed().isEmpty()) {
                rawLines << QStringLiteral("  [Thinking %1 симв.]: %2").arg(lt.reasoningChars).arg(lt.reasoningSnippet.trimmed());
            }
            if (!lt.errorText.isEmpty()) {
                rawLines << QStringLiteral("  [Ошибка]: %1").arg(lt.errorText);
            }
        }
        rawLines << QString();
    }
    rawLines << QStringLiteral("=== Вызовы инструментов (%1) ===").arg(c.trace.size());
    for (const auto &t : c.trace) {
        const QString argsPretty = QString::fromUtf8(QJsonDocument(t.rawArgs).toJson(QJsonDocument::Indented));
        const QString norm = t.normalizationNotes.isEmpty()
            ? QString()
            : QStringLiteral(" [нормализовано: %1]").arg(t.normalizationNotes.join(QStringLiteral(", ")));
        rawLines << QStringLiteral("[Ход %1 / Шаг %2] %3%4 → %5 (%6 мс)")
                        .arg(t.turnIndex).arg(t.stepIndex)
                        .arg(t.toolName, norm, t.ok ? QStringLiteral("OK") : QStringLiteral("ERR"))
                        .arg(t.elapsedMs);
        rawLines << QStringLiteral("  Args: ") + argsPretty;
        rawLines << QStringLiteral("  Result: ") + (t.ok ? t.resultSummary : t.errorText);
    }
    if (!c.finalAnswer.isEmpty()) {
        rawLines << QString() << QStringLiteral("=== Финальный ответ модели ===") << c.finalAnswer;
    }
    mInspectorRawView->setPlainText(rawLines.join(QLatin1Char('\n')));

    // 2. Build rich formatted HTML Dialog View via AiTranscriptRenderer
    mInspectorDialogView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(dark, 9));
    const QString cardBg = dark ? QStringLiteral("#161b26") : QStringLiteral("#f8fafc");
    const QString borderCol = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString statusCol = c.skipped ? QStringLiteral("#64748b") : (c.passed ? QStringLiteral("#15803d") : QStringLiteral("#dc2626"));
    const QString statusBadge = c.skipped ? QStringLiteral("⏭ SKIP") : (c.passed ? QStringLiteral("✅ PASS") : QStringLiteral("❌ FAIL"));

    QString html;
    html += QStringLiteral(
        "<div style='padding:8px 12px; background:%1; border:1px solid %2; border-radius:6px; margin-bottom:8px;'>"
        "<div style='font-size:10pt; margin-bottom:4px;'>"
        "<span style='background:%3; color:#fff; padding:1px 7px; border-radius:4px; font-weight:700;'>%4</span> "
        "<b>%5</b> <code style='color:#64748b;'>(%6)</code></div>"
        "<div style='font-size:8.5pt;'>"
        "<b>Проверки:</b> %7/%8 · <b>Время:</b> %9 (LLM %10 / инстр. %11) · <b>TTFT:</b> %12 · <b>Скорость:</b> %13 т/с<br>"
        "<b>Токены:</b> %14 in (кэш %15) / %16 out · <b>Рассуждения:</b> %17 симв. · "
        "<b>CoT-абортов:</b> %18 · <b>LoopBlock:</b> %19 · <b>DWG:</b> %20 (кол:%21, сборок:%22)"
        "</div>")
        .arg(cardBg, borderCol, statusCol, statusBadge,
             (c.title.isEmpty() ? c.caseId : c.title).toHtmlEscaped(),
             c.caseId.toHtmlEscaped())
        .arg(c.checksPassed).arg(c.checksTotal)
        .arg(formatDurationSec(c.elapsedMs), formatDurationSec(c.llmElapsedMs), formatDurationSec(c.toolsElapsedMs),
             c.avgTtftMs >= 0 ? QStringLiteral("%1 мс").arg(c.avgTtftMs) : QStringLiteral("—"),
             QString::number(c.tokensPerSec, 'f', 1))
        .arg(c.promptTokens).arg(c.cachedTokens).arg(c.completionTokens)
        .arg(c.reasoningChars).arg(c.reasoningLoopAborts).arg(c.loopBreakerBlocks)
        .arg(c.dwgQualityScore).arg(c.dwgPaperCollisions).arg(c.dwgRebuildCount);
    if (!c.skipOrFatalError.isEmpty()) {
        html += themed(QStringLiteral("<div style='color:#dc2626; margin-top:4px;'><b>Причина/ошибка:</b> %1</div>"), dark)
                    .arg(c.skipOrFatalError.toHtmlEscaped());
    }
    html += QStringLiteral("</div>");

    if (!c.checks.isEmpty()) {
        html += QStringLiteral("<table style='width:100%%; border-collapse:collapse; font-size:8.5pt; margin-bottom:8px;'>");
        for (const auto &chk : c.checks) {
            const QString rowBg = chk.passed
                ? (dark ? QStringLiteral("#0f2318") : QStringLiteral("#f0fdf4"))
                : (dark ? QStringLiteral("#2a1215") : QStringLiteral("#fef2f2"));
            html += QStringLiteral(
                "<tr style='background:%1;'>"
                "<td style='padding:3px 6px; border:1px solid %2; width:22px; text-align:center;'>%3</td>"
                "<td style='padding:3px 6px; border:1px solid %2;'><b>%4</b></td>"
                "<td style='padding:3px 6px; border:1px solid %2; color:#64748b;'>%5</td>"
                "</tr>")
                .arg(rowBg, borderCol,
                     chk.passed ? QStringLiteral("✅") : QStringLiteral("❌"),
                     chk.name.toHtmlEscaped(),
                     chk.detail.toHtmlEscaped());
        }
        html += QStringLiteral("</table>");
    }

    for (int pi = 0; pi < c.userPrompts.size(); ++pi) {
        const QString &up = c.userPrompts[pi].trimmed();
        if (up.isEmpty()) continue;
        html += QStringLiteral(
            "<div style='margin:4px 0; padding:6px 10px; border-left:3px solid #0284c7; "
            "background:%1; border-radius:6px; font-size:9pt;'>"
            "<div style='font-size:8pt; color:#0284c7; font-weight:700;'>👤 Задание (ход %2)</div>"
            "<div style='white-space:pre-wrap;'>%3</div></div>")
            .arg(dark ? QStringLiteral("#0f2133") : QStringLiteral("#f0f9ff"))
            .arg(pi + 1)
            .arg(up.toHtmlEscaped());
    }

    // Group LLM steps & tool calls chronologically by (turnIndex, stepIndex)
    QMap<QPair<int, int>, QList<AiEvalLlmCallTrace>> llmByStep;
    QMap<QPair<int, int>, QList<AiEvalToolTrace>> toolsByStep;
    for (const auto &lt : c.llmTrace) {
        llmByStep[{lt.turnIndex, lt.stepIndex}].append(lt);
    }
    for (const auto &t : c.trace) {
        toolsByStep[{t.turnIndex, t.stepIndex}].append(t);
    }
    QList<QPair<int, int>> allKeys = llmByStep.keys();
    for (const auto &k : toolsByStep.keys()) {
        if (!allKeys.contains(k)) allKeys.append(k);
    }
    std::sort(allKeys.begin(), allKeys.end());
    for (const auto &k : allKeys) {
        for (const auto &lt : llmByStep.value(k)) {
            if (lt.reasoningChars > 0 || lt.reasoningLoopAborted || !lt.ok) {
                html += renderThinkingCardHtml(lt, dark, 2000);
            }
        }
        for (const auto &t : toolsByStep.value(k)) {
            html += renderToolCardHtml(t, dark, /*fullDetails=*/true);
        }
    }

    if (!c.finalAnswer.trimmed().isEmpty()) {
        html += QStringLiteral(
            "<div style='margin:6px 0; padding:8px 12px; border-left:3px solid #6366f1; "
            "background:%1; border-radius:6px;'>"
            "<div style='font-size:8.5pt; color:#6366f1; font-weight:700; margin-bottom:4px;'>🤖 Финальный ответ модели</div>%2</div>")
            .arg(dark ? QStringLiteral("#151924") : QStringLiteral("#ffffff"),
                 AiTranscriptRenderer::formatMarkdownToHtml(c.finalAnswer, dark));
    }

    // Inline image thumbnails + clickable artifact links
    QStringList thumbCards;
    for (int ai = 0; ai < c.generatedArtifacts.size(); ++ai) {
        const QString &ap = c.generatedArtifacts[ai];
        auto *item = new QListWidgetItem(QDir::toNativeSeparators(ap), mInspectorArtifactsList);
        item->setData(Qt::UserRole, ap);

        if (ap.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive) && QFileInfo::exists(ap)) {
            const QString dataUri = AiTranscriptRenderer::makeThumbnailDataUri(ap, 260, 180);
            if (!dataUri.isEmpty()) {
                thumbCards << QStringLiteral(
                    "<a href='eval-artifact://%1' style='text-decoration:none;'>"
                    "<img src='%2' style='border:1px solid %3; border-radius:4px; margin:3px;'/></a>")
                    .arg(ai).arg(dataUri, borderCol);
            }
        }
    }
    if (!thumbCards.isEmpty()) {
        html += QStringLiteral("<div style='margin-top:6px;'><b>Превью изображений (клик открывает файл):</b><br>%1</div>")
                    .arg(thumbCards.join(QString()));
    }

    mInspectorDialogView->setHtml(html);
}

void AiEvalDialog::onInspectorAnchorClicked(const QUrl &url)
{
    if (url.scheme() == QLatin1String("eval-artifact")) {
        bool ok = false;
        const int ai = url.host().isEmpty()
            ? url.path().mid(1).toInt(&ok)
            : url.host().toInt(&ok);
        if (ok && mInspectorArtifactsList && ai >= 0 && ai < mInspectorArtifactsList->count()) {
            const QString p = mInspectorArtifactsList->item(ai)->data(Qt::UserRole).toString();
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                QDesktopServices::openUrl(QUrl::fromLocalFile(p));
            }
        }
    }
}

void AiEvalDialog::onOpenSelectedArtifact()
{
    if (!mInspectorArtifactsList || !mInspectorArtifactsList->currentItem()) return;
    const QString p = mInspectorArtifactsList->currentItem()->data(Qt::UserRole).toString();
    if (!p.isEmpty() && QFileInfo::exists(p)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(p));
    }
}

void AiEvalDialog::onOpenReportClicked()
{
    if (!mLastSuite.markdownReportPath.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(mLastSuite.markdownReportPath));
    }
}

void AiEvalDialog::onOpenMatrixClicked()
{
    const QString dir = effectiveReportsDir();
    QString mdPath;
    if (AiEvalEngine::generateComparisonMatrix(dir, &mdPath, nullptr) && !mdPath.isEmpty()) {
        mStatusLabel->setText(tr("A/B-матрица обновлена: %1").arg(QDir::toNativeSeparators(mdPath)));
        QDesktopServices::openUrl(QUrl::fromLocalFile(mdPath));
    } else {
        QMessageBox::information(this, tr("Нет данных для A/B-матрицы"),
                                 tr("В папке отчётов (%1) пока нет сохранённых прогонов.")
                                     .arg(QDir::toNativeSeparators(dir)));
    }
}

void AiEvalDialog::onOpenFolderClicked()
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(effectiveReportsDir()));
}

void AiEvalDialog::onCopyPathClicked()
{
    if (!mLastSuite.markdownReportPath.isEmpty()) {
        QApplication::clipboard()->setText(QDir::toNativeSeparators(mLastSuite.markdownReportPath));
        mStatusLabel->setText(tr("Путь к отчёту скопирован в буфер обмена."));
    }
}
