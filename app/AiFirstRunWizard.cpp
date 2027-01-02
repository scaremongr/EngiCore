#include "AiFirstRunWizard.h"
#include "AiStandaloneHostBridge.h"

#include "AiDomainGuide.h"
#include "AiDwgEngine.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "AiSettingsDialog.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLibrary>
#include <QLineEdit>
#include <QListWidget>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

namespace {

constexpr auto kFirstRunSeenKey = "standalone/first_run_seen";
constexpr auto kStandardsKey = "standards/default_profile";
constexpr auto kDemoFolder = "house_2f_pilot";

QSettings hostSettings()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
}

bool isLocalServer(AiProviderType type)
{
    return type == AiProviderType::Ollama || type == AiProviderType::LmStudioOrVllm;
}

bool pdfModuleAvailable()
{
#ifdef Q_OS_WIN
    // Qt6Pdf.dll is delay-loaded, so a missing file must be detected without touching its symbols.
#ifdef QT_DEBUG
    return QLibrary(QStringLiteral("Qt6Pdfd")).load();
#else
    return QLibrary(QStringLiteral("Qt6Pdf")).load();
#endif
#else
    return true; // linked directly: the process would not have started without it
#endif
}

} // namespace

AiFirstRunWizard::AiFirstRunWizard(QWidget *parent)
    : QDialog(parent)
{
    setObjectName(QStringLiteral("aiFirstRunWizard"));
    setWindowTitle(tr("Быстрая настройка AiEngineer"));
    setModal(false);
    setAttribute(Qt::WA_QuitOnClose, false);
    resize(680, 560);

    mClient = new AiLlmClient(this);
    mProbeNet = new QNetworkAccessManager(this);
    mProbeNet->setProxy(QNetworkProxy::NoProxy); // loopback probes must never go through a proxy

    auto *root = new QVBoxLayout(this);
    mStepLabel = new QLabel(this);
    mStepLabel->setObjectName(QStringLiteral("aiWizardStepLabel"));
    mStepLabel->setStyleSheet(QStringLiteral("font-size: 12pt; font-weight: 600;"));
    root->addWidget(mStepLabel);

    mPages = new QStackedWidget(this);
    mPages->addWidget(buildDiagnosticsPage());
    mPages->addWidget(buildConnectionPage());
    mPages->addWidget(buildWorkspacePage());
    root->addWidget(mPages, 1);

    auto *nav = new QHBoxLayout();
    auto *laterBtn = new QPushButton(tr("Настроить позже"), this);
    laterBtn->setObjectName(QStringLiteral("aiWizardLaterBtn"));
    laterBtn->setAutoDefault(false);
    mBackBtn = new QPushButton(tr("Назад"), this);
    mBackBtn->setObjectName(QStringLiteral("aiWizardBackBtn"));
    mBackBtn->setAutoDefault(false);
    mNextBtn = new QPushButton(this);
    mNextBtn->setObjectName(QStringLiteral("aiWizardNextBtn"));
    mNextBtn->setDefault(true);
    nav->addWidget(laterBtn);
    nav->addStretch(1);
    nav->addWidget(mBackBtn);
    nav->addWidget(mNextBtn);
    root->addLayout(nav);

    connect(laterBtn, &QPushButton::clicked, this, &AiFirstRunWizard::reject);
    connect(mBackBtn, &QPushButton::clicked, this, [this]() { goToStep(currentStep() - 1); });
    connect(mNextBtn, &QPushButton::clicked, this, [this]() {
        if (currentStep() < StepWorkspace) {
            goToStep(currentStep() + 1);
            return;
        }
        QString err;
        if (!applyAndFinish(&err)) mFolderStatus->setText(err);
    });
    connect(mClient, &AiLlmClient::testFinished, this, [this](bool ok, const QString &message) {
        mTestBtn->setEnabled(true);
        mTestStatus->setText(ok ? tr("✅ Соединение работает. %1").arg(message)
                                : tr("❌ Не удалось подключиться: %1").arg(message + QLatin1Char('\n') + AiLlmClient::adviceForError(message)).trimmed());
        emit connectionTested(ok, message);
    });

    refreshCandidateList();
    goToStep(StepDiagnostics);
}

AiFirstRunWizard::~AiFirstRunWizard() = default;

bool AiFirstRunWizard::hasSavedProviderProfile()
{
    QSettings st = hostSettings();
    int active = -1;
    int helper = -1;
    return !AiSettingsDialog::loadProfilesFromSettings(st, active, helper).isEmpty();
}

bool AiFirstRunWizard::shouldAutoShow()
{
    const QByteArray skip = qgetenv("AICORE_SKIP_FIRST_RUN").trimmed();
    if (!skip.isEmpty() && skip != "0") return false;
    const QString platform = QGuiApplication::platformName();
    if (platform == QLatin1String("offscreen") || platform == QLatin1String("minimal")) return false;
    if (AiPrivacyShield::isLocalPilotProfile()) return false;
    if (hostSettings().value(QLatin1String(kFirstRunSeenKey), false).toBool()) return false;
    return !hasSavedProviderProfile();
}

QStringList AiFirstRunWizard::standardsProfileIds()
{
    return {QStringLiteral("RU_GOST"), QStringLiteral("ISO_5457"),
            QStringLiteral("ASME_Y14"), QStringLiteral("UNIVERSAL")};
}

QString AiFirstRunWizard::savedStandardsProfile()
{
    const QString raw = hostSettings().value(QLatin1String(kStandardsKey)).toString();
    return AiDomainGuide::normalizeStandardsProfileId(
        raw.trimmed().isEmpty() ? AiHostRegistry::host()->activeStandardsProfileId() : raw);
}

QWidget *AiFirstRunWizard::buildDiagnosticsPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);

    auto *coreBox = new QGroupBox(tr("Инженерные движки"), page);
    auto *coreLay = new QFormLayout(coreBox);
    mCadStatus = new QLabel(tr("Проверка…"), coreBox);
    mCadStatus->setObjectName(QStringLiteral("aiWizardCadStatus"));
    mCadStatus->setWordWrap(true);
    mCadStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mPdfStatus = new QLabel(tr("Проверка…"), coreBox);
    mPdfStatus->setObjectName(QStringLiteral("aiWizardPdfStatus"));
    mPdfStatus->setWordWrap(true);
    coreLay->addRow(tr("Чертежи DWG/DXF:"), mCadStatus);
    coreLay->addRow(tr("Документы PDF:"), mPdfStatus);
    lay->addWidget(coreBox);

    auto *prefBox = new QGroupBox(tr("Оформление"), page);
    auto *prefLay = new QFormLayout(prefBox);
    mStandardsCombo = new QComboBox(prefBox);
    mStandardsCombo->setObjectName(QStringLiteral("aiWizardStandardsCombo"));
    mStandardsCombo->addItem(tr("ГОСТ / СПДС / ЕСКД (Россия)"), QStringLiteral("RU_GOST"));
    mStandardsCombo->addItem(tr("ISO 5457 / 7200 (международный)"), QStringLiteral("ISO_5457"));
    mStandardsCombo->addItem(tr("ASME Y14 (США)"), QStringLiteral("ASME_Y14"));
    mStandardsCombo->addItem(tr("Универсальный, без привязки к стандарту"), QStringLiteral("UNIVERSAL"));
    mStandardsNote = new QLabel(prefBox);
    mStandardsNote->setObjectName(QStringLiteral("aiWizardStandardsNote"));
    mStandardsNote->setWordWrap(true);
    mThemeCombo = new QComboBox(prefBox);
    mThemeCombo->setObjectName(QStringLiteral("aiWizardThemeCombo"));
    mThemeCombo->addItem(tr("Системная"), AiStandaloneHostBridge::SystemTheme);
    mThemeCombo->addItem(tr("Светлая"), AiStandaloneHostBridge::LightTheme);
    mThemeCombo->addItem(tr("Тёмная"), AiStandaloneHostBridge::DarkTheme);
    mThemeCombo->setCurrentIndex(mThemeCombo->findData(AiStandaloneHostBridge::instance().themeMode()));
    prefLay->addRow(tr("Стандарт чертежей:"), mStandardsCombo);
    prefLay->addRow(QString(), mStandardsNote);
    prefLay->addRow(tr("Тема:"), mThemeCombo);
    lay->addWidget(prefBox);
    lay->addStretch(1);

    setStandardsProfile(savedStandardsProfile());
    updateStandardsNote();
    connect(mStandardsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { updateStandardsNote(); });
    connect(mThemeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        AiStandaloneHostBridge::instance().setThemeMode(mThemeCombo->currentData().toInt());
    });
    return page;
}

QWidget *AiFirstRunWizard::buildConnectionPage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    auto *hint = new QLabel(tr("Выберите модель. Локальные серверы и установленные CLI находятся автоматически; "
                               "для облачных сервисов нужен ключ API. Ключ хранится в защищённых настройках "
                               "и передаётся только выбранному сервису."), page);
    hint->setWordWrap(true);
    lay->addWidget(hint);

    mCandidateList = new QListWidget(page);
    mCandidateList->setObjectName(QStringLiteral("aiWizardCandidateList"));
    lay->addWidget(mCandidateList, 1);

    auto *form = new QFormLayout();
    mModelEdit = new QLineEdit(page);
    mModelEdit->setObjectName(QStringLiteral("aiWizardModelEdit"));
    mApiKeyEdit = new QLineEdit(page);
    mApiKeyEdit->setObjectName(QStringLiteral("aiWizardApiKeyEdit"));
    mApiKeyEdit->setEchoMode(QLineEdit::Password);
    mExtraEdit = new QLineEdit(page);
    mExtraEdit->setObjectName(QStringLiteral("aiWizardExtraEdit"));
    mExtraLabel = new QLabel(page);
    form->addRow(tr("Модель:"), mModelEdit);
    form->addRow(tr("Ключ API:"), mApiKeyEdit);
    form->addRow(mExtraLabel, mExtraEdit);
    lay->addLayout(form);

    auto *testRow = new QHBoxLayout();
    mTestBtn = new QPushButton(tr("Проверить соединение"), page);
    mTestBtn->setObjectName(QStringLiteral("aiWizardTestBtn"));
    mTestBtn->setAutoDefault(false);
    auto *rescanBtn = new QPushButton(tr("Искать снова"), page);
    rescanBtn->setObjectName(QStringLiteral("aiWizardRescanBtn"));
    rescanBtn->setAutoDefault(false);
    testRow->addWidget(mTestBtn);
    testRow->addWidget(rescanBtn);
    testRow->addStretch(1);
    lay->addLayout(testRow);
    mTestStatus = new QLabel(page);
    mTestStatus->setObjectName(QStringLiteral("aiWizardTestStatus"));
    mTestStatus->setWordWrap(true);
    mTestStatus->setTextFormat(Qt::PlainText);
    lay->addWidget(mTestStatus);

    connect(mCandidateList, &QListWidget::currentRowChanged, this, [this](int) { onCandidateChanged(); });
    connect(mTestBtn, &QPushButton::clicked, this, &AiFirstRunWizard::testSelectedConnection);
    connect(rescanBtn, &QPushButton::clicked, this, &AiFirstRunWizard::detectAiBackends);
    return page;
}

QWidget *AiFirstRunWizard::buildWorkspacePage()
{
    auto *page = new QWidget(this);
    auto *lay = new QVBoxLayout(page);
    auto *hint = new QLabel(tr("Укажите папку с чертежами и документами проекта. Её можно сменить в любой момент "
                               "через меню «Файл»."), page);
    hint->setWordWrap(true);
    lay->addWidget(hint);

    auto *row = new QHBoxLayout();
    mFolderEdit = new QLineEdit(page);
    mFolderEdit->setObjectName(QStringLiteral("aiWizardFolderEdit"));
    auto *browseBtn = new QPushButton(tr("Обзор…"), page);
    browseBtn->setAutoDefault(false);
    row->addWidget(mFolderEdit, 1);
    row->addWidget(browseBtn);
    lay->addLayout(row);

    struct DemoSpec { const char *dirName; QString label; };
    const QList<DemoSpec> demoSpecs = {
        {"house_2f_pilot",        tr("🏗 Двухэтажный дом (АР / КР / ИОС · BIM)")},
        {"mech_reducer_eskd_iso", tr("⚙️ Приводной узел (ЕСКД / ISO · STEP 3D)")},
        {"mep_power_and_hvac",    tr("⚡ Электроснабжение и вентиляция (ЭОМ / ОВ)")}
    };
    auto findNamedDemo = [](const QString &folderName) -> QString {
        QDir dir(QCoreApplication::applicationDirPath());
        for (int up = 0; up < 5; ++up) {
            const QString path = dir.filePath(QStringLiteral("examples/") + folderName);
            if (QFileInfo(path).isDir()) return QDir::cleanPath(path);
            if (!dir.cdUp()) break;
        }
        return {};
    };

    auto *demoRow = new QHBoxLayout();
    auto *demoCombo = new QComboBox(page);
    demoCombo->setObjectName(QStringLiteral("aiWizardDemoCombo"));
    for (const DemoSpec &ds : demoSpecs) {
        const QString p = findNamedDemo(QLatin1String(ds.dirName));
        if (!p.isEmpty()) {
            demoCombo->addItem(ds.label, p);
        }
    }
    const QString demo = findDemoProject();
    if (demoCombo->count() == 0 && !demo.isEmpty()) {
        demoCombo->addItem(tr("Двухэтажный дом"), demo);
    }
    demoCombo->setVisible(demoCombo->count() > 1);

    auto *demoBtn = new QPushButton(demoCombo->count() > 1
                                        ? tr("Открыть выбранный демо-проект")
                                        : tr("Открыть демо-проект «Двухэтажный дом»"),
                                    page);
    demoBtn->setObjectName(QStringLiteral("aiWizardDemoBtn"));
    demoBtn->setAutoDefault(false);
    demoBtn->setEnabled(demoCombo->count() > 0);
    if (demoCombo->count() == 0) demoBtn->setToolTip(tr("Папка examples не входит в эту сборку."));
    if (demoCombo->count() > 1) demoRow->addWidget(demoCombo, 1);
    demoRow->addWidget(demoBtn);
    lay->addLayout(demoRow);

    mFolderStatus = new QLabel(page);
    mFolderStatus->setObjectName(QStringLiteral("aiWizardFolderStatus"));
    mFolderStatus->setWordWrap(true);
    mFolderStatus->setTextFormat(Qt::PlainText);
    lay->addWidget(mFolderStatus);
    lay->addStretch(1);

    connect(browseBtn, &QPushButton::clicked, this, [this]() {
        const QString start = workspaceFolder().isEmpty() ? QDir::homePath() : workspaceFolder();
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Рабочая папка проекта"), start);
        if (!dir.isEmpty()) setWorkspaceFolder(dir);
    });
    connect(demoBtn, &QPushButton::clicked, this, [this, demoCombo, demo]() {
        const QString chosenDemo = (demoCombo && demoCombo->count() > 0)
            ? demoCombo->currentData().toString()
            : demo;
        const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        QString err;
        const QString created = copyDemoProject(chosenDemo, QDir(docs).filePath(QStringLiteral("AiEngineer")), &err);
        if (created.isEmpty()) {
            mFolderStatus->setText(err);
            return;
        }
        setWorkspaceFolder(created);
        mFolderStatus->setText(tr("Демо-проект скопирован: %1").arg(QDir::toNativeSeparators(created)));
    });
    return page;
}

QString AiFirstRunWizard::findDemoProject()
{
    QDir dir(QCoreApplication::applicationDirPath());
    for (int up = 0; up < 5; ++up) {
        const QString path = dir.filePath(QStringLiteral("examples/") + QLatin1String(kDemoFolder));
        if (QFileInfo(path).isDir()) return QDir::cleanPath(path);
        if (!dir.cdUp()) break;
    }
    return {};
}

QString AiFirstRunWizard::copyDemoProject(const QString &sourceDir, const QString &destParent, QString *errOut)
{
    auto fail = [errOut](const QString &msg) {
        if (errOut) *errOut = msg;
        return QString();
    };
    if (sourceDir.isEmpty() || !QFileInfo(sourceDir).isDir()) return fail(tr("Демо-проект не найден."));

    // Always create a fresh sibling folder: an earlier copy may already contain user work.
    const QDir parent(destParent);
    QString folderBase = QFileInfo(QDir::cleanPath(sourceDir)).fileName().trimmed();
    if (folderBase.isEmpty()) folderBase = QLatin1String(kDemoFolder);
    QString target = parent.filePath(folderBase);
    for (int n = 2; QFileInfo::exists(target); ++n) {
        target = parent.filePath(QStringLiteral("%1_%2").arg(folderBase).arg(n));
    }
    if (!QDir().mkpath(target)) {
        return fail(tr("Не удалось создать папку %1").arg(QDir::toNativeSeparators(target)));
    }

    const QDir src(sourceDir);
    QDirIterator it(sourceDir, QDir::AllEntries | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString dst = QDir(target).filePath(src.relativeFilePath(path));
        if (it.fileInfo().isDir()) {
            QDir().mkpath(dst);
            continue;
        }
        QDir().mkpath(QFileInfo(dst).absolutePath());
        if (!QFile::copy(path, dst)) {
            return fail(tr("Не удалось скопировать %1").arg(QDir::toNativeSeparators(path)));
        }
        QFile::setPermissions(dst, QFile::permissions(dst) | QFileDevice::WriteOwner);
    }
    return QDir::cleanPath(target);
}

void AiFirstRunWizard::setLocalEndpoints(const QString &ollamaRoot, const QString &lmStudioRoot)
{
    mOllamaRoot = ollamaRoot;
    mLmStudioRoot = lmStudioRoot;
}

void AiFirstRunWizard::startDiagnostics()
{
    mPdfStatus->setText(pdfModuleAvailable()
        ? tr("✅ QtPdf готов: просмотр, текст и выделение областей")
        : tr("⚠️ Модуль Qt6Pdf не найден рядом с программой, просмотр PDF недоступен"));

    const QString exe = AiDwgEngine::findDwgCoreExe();
    if (exe.isEmpty()) {
        const QString msg = tr("❌ AiDwgCore не найден. Чертежи недоступны; проверьте, что папка dwg_core "
                               "распакована целиком.");
        mCadStatus->setText(msg);
        emit cadDiagnosticsFinished(false, msg);
    } else {
        mCadStatus->setText(tr("Запуск AiDwgCore…"));
        QPointer<AiFirstRunWizard> guard(this);
        QThread *worker = QThread::create([guard, exe]() {
            const QJsonObject batch = AiDwgEngine::runDwgBatch(
                QJsonArray{QJsonObject{{QStringLiteral("op"), QStringLiteral("capabilities")}}}, true, 20000);
            const QJsonObject resp = batch.value(QStringLiteral("ok")).toBool()
                ? batch.value(QStringLiteral("result")).toObject()
                      .value(QStringLiteral("results")).toArray().at(0).toObject()
                : batch;
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, exe, resp]() {
                if (!guard) return;
                const bool ok = resp.value(QStringLiteral("ok")).toBool();
                const QJsonObject res = resp.value(QStringLiteral("result")).toObject();
                const QString version = res.value(QStringLiteral("protocol_version")).toVariant().toString();
                const QString msg = ok
                    ? tr("✅ AiDwgCore готов%1: DWG/DXF, экспорт в PDF, шрифты SHX\n%2")
                          .arg(version.isEmpty() ? QString() : tr(", протокол %1").arg(version),
                               QDir::toNativeSeparators(exe))
                    : tr("❌ AiDwgCore найден, но не отвечает: %1").arg(resp.value(QStringLiteral("error")).toString());
                guard->mCadStatus->setText(msg);
                emit guard->cadDiagnosticsFinished(ok, msg);
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
    }
    detectAiBackends();
}

void AiFirstRunWizard::detectAiBackends()
{
    if (AiPrivacyShield::isLocalPilotProfile()) {
        mTestStatus->setText(tr("Режим локального пилота: подключение моделей отключено политикой."));
        return;
    }
    probeLocalServer(QStringLiteral("ollama"), mOllamaRoot, QStringLiteral("/api/tags"));
    probeLocalServer(QStringLiteral("lmstudio"), mLmStudioRoot, QStringLiteral("/v1/models"));

    for (const AiProviderProfile &p : std::as_const(mCandidates)) {
        if (!AiLlmClient::isCliSubscriptionProvider(p.provider)) continue;
        mCandidateNotes.insert(p.id, AiLlmClient::resolveCliExecutable(p.provider).isEmpty()
                                         ? tr("не установлен") : tr("✅ установлен"));
    }
    refreshCandidateList();
}

void AiFirstRunWizard::probeLocalServer(const QString &serverId, const QString &root, const QString &probePath)
{
    QNetworkRequest req(QUrl(root + probePath));
    req.setTransferTimeout(2500);
    QNetworkReply *reply = mProbeNet->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, serverId, root]() {
        reply->deleteLater();
        QStringList models;
        bool found = false;
        if (reply->error() == QNetworkReply::NoError) {
            const QJsonObject body = QJsonDocument::fromJson(reply->readAll()).object();
            const bool ollama = serverId == QLatin1String("ollama");
            const QString listKey = ollama ? QStringLiteral("models") : QStringLiteral("data");
            found = body.value(listKey).isArray(); // another service on this port is not a model server
            for (const QJsonValue &v : body.value(listKey).toArray()) {
                const QString name = v.toObject().value(ollama ? QStringLiteral("name") : QStringLiteral("id")).toString();
                if (!name.isEmpty()) models.append(name);
            }
        }
        const AiProviderType type = serverId == QLatin1String("ollama") ? AiProviderType::Ollama
                                                                        : AiProviderType::LmStudioOrVllm;
        for (AiProviderProfile &p : mCandidates) {
            if (p.provider != type) continue;
            p.baseUrl = root + QStringLiteral("/v1");
            if (!models.isEmpty()) {
                p.model = models.first();
                p.supportsVision = AiLlmClient::guessModelSupportsVision(p.model, p.provider);
            }
            mCandidateNotes.insert(p.id, !found ? tr("не запущен")
                                       : models.isEmpty() ? tr("⚠️ запущен, но модели не загружены")
                                                          : tr("✅ запущен, моделей: %1").arg(models.size()));
        }
        refreshCandidateList();
        emit localServerProbed(serverId, found, models);
    });
}

void AiFirstRunWizard::refreshCandidateList()
{
    if (mCandidates.isEmpty()) {
        static const QList<AiProviderType> kOrder = {
            AiProviderType::Ollama, AiProviderType::LmStudioOrVllm,
            AiProviderType::ClaudeCli, AiProviderType::CodexCli, AiProviderType::AntigravityCli,
            AiProviderType::OpenRouter, AiProviderType::OpenAI, AiProviderType::AnthropicClaude,
            AiProviderType::GoogleGemini, AiProviderType::DeepSeek, AiProviderType::GigaChat,
            AiProviderType::YandexGpt};
        const QList<AiProviderProfile> presets = AiLlmClient::builtInPresets();
        for (AiProviderType type : kOrder) {
            for (const AiProviderProfile &p : presets) {
                if (p.provider == type) {
                    mCandidates.append(p);
                    break;
                }
            }
        }
    }

    const QString keepId = selectedProfile().id;
    {
        const QSignalBlocker block(mCandidateList);
        mCandidateList->clear();
        for (const AiProviderProfile &p : std::as_const(mCandidates)) {
            QString note = mCandidateNotes.value(p.id);
            if (note.isEmpty() && !isLocalServer(p.provider) && !AiLlmClient::isCliSubscriptionProvider(p.provider)) {
                note = tr("нужен ключ API");
            }
            auto *item = new QListWidgetItem(
                note.isEmpty() ? p.displayName : QStringLiteral("%1 · %2").arg(p.displayName, note), mCandidateList);
            item->setData(Qt::UserRole, p.id);
        }
    }
    if (!keepId.isEmpty()) selectCandidate(keepId);
}

bool AiFirstRunWizard::selectCandidate(const QString &profileId)
{
    for (int row = 0; row < mCandidateList->count(); ++row) {
        if (mCandidateList->item(row)->data(Qt::UserRole).toString() != profileId) continue;
        if (mCandidateList->currentRow() == row) onCandidateChanged();
        else mCandidateList->setCurrentRow(row);
        return true;
    }
    return false;
}

void AiFirstRunWizard::onCandidateChanged()
{
    const int row = mCandidateList->currentRow();
    const bool valid = row >= 0 && row < mCandidates.size();
    mTestBtn->setEnabled(valid);
    mModelEdit->setEnabled(valid);
    if (!valid) return;

    const AiProviderProfile &p = mCandidates.at(row);
    const bool needsKey = !isLocalServer(p.provider) && !AiLlmClient::isCliSubscriptionProvider(p.provider);
    // Never carry a key typed for one provider over to another one.
    if (mApiKeyEdit->property("profileId").toString() != p.id) {
        mApiKeyEdit->clear();
        mApiKeyEdit->setProperty("profileId", p.id);
        mTestStatus->clear();
        mModelEdit->setText(p.model);
        mExtraEdit->setText(p.extraParam);
    } else if (isLocalServer(p.provider)) {
        mModelEdit->setText(p.model); // a finished probe reports the really installed model
    }
    mApiKeyEdit->setEnabled(needsKey);
    mApiKeyEdit->setPlaceholderText(needsKey ? tr("Вставьте ключ") : tr("Не требуется"));

    const bool extra = p.provider == AiProviderType::YandexGpt || p.provider == AiProviderType::GigaChat;
    mExtraLabel->setText(p.provider == AiProviderType::YandexGpt ? tr("Folder ID:") : tr("Scope:"));
    mExtraLabel->setVisible(extra);
    mExtraEdit->setVisible(extra);

    if (AiLlmClient::isCliSubscriptionProvider(p.provider) &&
        AiLlmClient::resolveCliExecutable(p.provider).isEmpty()) {
        mTestStatus->setText(AiLlmClient::cliInstallHint(p.provider));
    }
}

AiProviderProfile AiFirstRunWizard::selectedProfile() const
{
    const int row = mCandidateList ? mCandidateList->currentRow() : -1;
    if (row < 0 || row >= mCandidates.size()) return {};
    AiProviderProfile p = mCandidates.at(row);
    if (mApiKeyEdit->property("profileId").toString() == p.id) {
        if (mApiKeyEdit->isEnabled()) p.apiKey = mApiKeyEdit->text().trimmed();
        if (!mModelEdit->text().trimmed().isEmpty()) p.model = mModelEdit->text().trimmed();
        p.extraParam = mExtraEdit->text().trimmed();
    }
    return p;
}

void AiFirstRunWizard::testSelectedConnection()
{
    const AiProviderProfile p = selectedProfile();
    if (p.id.isEmpty()) return;
    if (!AiSettingsDialog::isProfileReadyForChat(p)) {
        const QString msg = tr("введите ключ API");
        mTestStatus->setText(tr("❌ Не удалось подключиться: %1").arg(msg));
        emit connectionTested(false, msg);
        return;
    }
    mTestBtn->setEnabled(false);
    mTestStatus->setText(tr("Проверка соединения…"));
    mClient->testConnection(p);
}

void AiFirstRunWizard::setStandardsProfile(const QString &profileId)
{
    const int idx = mStandardsCombo->findData(AiDomainGuide::normalizeStandardsProfileId(profileId));
    if (idx >= 0) mStandardsCombo->setCurrentIndex(idx);
}

QString AiFirstRunWizard::standardsProfile() const
{
    return mStandardsCombo->currentData().toString();
}

void AiFirstRunWizard::updateStandardsNote()
{
    // Report what the engine really uses: the host bridge owns the active profile.
    const QString active = AiDomainGuide::normalizeStandardsProfileId(
        AiHostRegistry::host()->activeStandardsProfileId());
    const bool differs = active != standardsProfile();
    mStandardsNote->setVisible(differs);
    mStandardsNote->setText(differs
        ? tr("Выбор будет сохранён, но сейчас ядро работает по профилю %1. "
             "Для другого стандарта укажите его в запросе к ИИ.").arg(active)
        : QString());
}

void AiFirstRunWizard::setWorkspaceFolder(const QString &folder)
{
    mFolderEdit->setText(QDir::toNativeSeparators(folder));
    mFolderStatus->clear();
}

QString AiFirstRunWizard::workspaceFolder() const
{
    const QString raw = mFolderEdit->text().trimmed();
    return raw.isEmpty() ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(raw));
}

int AiFirstRunWizard::currentStep() const
{
    return mPages->currentIndex();
}

void AiFirstRunWizard::goToStep(int step)
{
    mPages->setCurrentIndex(qBound(int(StepDiagnostics), step, int(StepWorkspace)));
    updateNavigation();
}

void AiFirstRunWizard::updateNavigation()
{
    static const char *const kTitles[] = {
        QT_TR_NOOP("Шаг 1 из 3 · Проверка окружения"),
        QT_TR_NOOP("Шаг 2 из 3 · Подключение ИИ"),
        QT_TR_NOOP("Шаг 3 из 3 · Рабочая папка")};
    const int step = currentStep();
    mStepLabel->setText(tr(kTitles[step]));
    mBackBtn->setEnabled(step > StepDiagnostics);
    mNextBtn->setText(step == StepWorkspace ? tr("Готово") : tr("Далее"));
}

bool AiFirstRunWizard::applyAndFinish(QString *errOut)
{
    const QString folder = workspaceFolder();
    if (!folder.isEmpty() && !QFileInfo(folder).isDir()) {
        if (errOut) *errOut = tr("Папка не найдена: %1").arg(QDir::toNativeSeparators(folder));
        return false;
    }

    QSettings st = hostSettings();
    st.setValue(QLatin1String(kStandardsKey), standardsProfile());

    // An incomplete choice (no key, CLI not installed) is not saved as a broken active profile.
    const AiProviderProfile chosen = selectedProfile();
    const bool cliMissing = AiLlmClient::isCliSubscriptionProvider(chosen.provider) &&
                            AiLlmClient::resolveCliExecutable(chosen.provider).isEmpty();
    if (!chosen.id.isEmpty() && !cliMissing && AiSettingsDialog::isProfileReadyForChat(chosen)) {
        int active = -1;
        int helper = -1;
        QList<AiProviderProfile> profiles = AiSettingsDialog::loadProfilesFromSettings(st, active, helper);
        int target = -1;
        for (int i = 0; i < profiles.size(); ++i) {
            if (profiles.at(i).id == chosen.id && !profiles.at(i).isCorporate) target = i;
        }
        if (target >= 0) {
            AiProviderProfile &p = profiles[target];
            p.baseUrl = chosen.baseUrl;
            p.model = chosen.model;
            p.apiKey = chosen.apiKey;
            p.extraParam = chosen.extraParam;
            p.supportsVision = chosen.supportsVision;
        } else {
            AiProviderProfile p = chosen;
            p.id = AiSettingsDialog::generateUniqueProfileId(chosen.id, profiles);
            profiles.append(p);
            target = profiles.size() - 1;
        }
        AiSettingsDialog::saveProfilesToSettings(st, profiles, target, helper);
    }
    st.sync();
    markFirstRunSeen();
    emit settingsApplied(folder);
    accept();
    return true;
}

void AiFirstRunWizard::markFirstRunSeen()
{
    hostSettings().setValue(QLatin1String(kFirstRunSeenKey), true);
}

void AiFirstRunWizard::reject()
{
    markFirstRunSeen();
    QDialog::reject();
}

void AiFirstRunWizard::closeEvent(QCloseEvent *event)
{
    markFirstRunSeen();
    QDialog::closeEvent(event);
}
