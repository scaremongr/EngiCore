// Independent audit: what the user sees. Real windows, real mouse and keyboard events, a scripted model behind a loopback
// HTTP server, temporary settings. Contrast limits come from WCAG 2.1 (4.5:1 for text, SC 1.4.3), sizes and texts from what is
// painted. With AICORE_UI_GALLERY=<folder> the slot `gallery` also writes a picture and a text list of every window.
#include "AiAgentService.h"
#include "AiArtifactPreviewPane.h"
#include "AiChangeRegisterWidget.h"
#include "AiChatDockWidget.h"
#include "AiChatSessionPane.h"
#include "AiCronSchedule.h"
#include "AiDialogTheme.h"
#include "AiDrawingMarkupDialog.h"
#include "AiEvalDialog.h"
#include "AiFirstRunWizard.h"
#include "AiHostBridge.h"
#include "AiIfc3dViewerWidget.h"
#include "AiKnowledgeBrowserWidget.h"
#include "AiOfficeStudioWidget.h"
#include "AiPlanReviewDialog.h"
#include "AiPromptLibraryDialog.h"
#include "AiSchedulerManager.h"
#include "AiSchedulesUi.h"
#include "AiSecurityAuditWidget.h"
#include "AiSessionStore.h"
#include "AiSessionsSidebar.h"
#include "AiSettingsDialog.h"
#include "AiStandaloneHostBridge.h"
#include "AiStandaloneMainWindow.h"
#include "AiUiAuditKit.h"
#include "AiWorkspaceExplorer.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QDirIterator>
#include <QFontDatabase>
#include <QGroupBox>
#include <QHeaderView>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QTabBar>
#include <QTableWidget>
#include <QTcpServer>
#include <QTreeView>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTextDocumentFragment>
#include <QTextFrame>
#include <QTextTable>
#include <QtTest>
#include <cmath>
#include <functional>

namespace {

QJsonArray arr(std::initializer_list<QJsonValue> v) { return QJsonArray(v); }
QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }

// ---- scripted model ------------------------------------------------------------------------------------------------

struct Say {
    QString text;
    QList<QPair<QString, QJsonObject>> calls;
    QString reasoning;
    int status = 200;
    QString error;
};

class Model : public QObject
{
public:
    QList<Say> script; // one entry per request; the last one repeats
    bool hold = false; // take the request, answer after release()
    int requests = 0;
    QList<QJsonObject> bodies;

    Model()
    {
        connect(&mSrv, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = mSrv.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, this, [this, s]() { read(s); });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
        mSrv.listen(QHostAddress::LocalHost, 0);
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/v1").arg(mSrv.serverPort()); }
    void release()
    {
        hold = false;
        for (const QPointer<QTcpSocket> &s : std::as_const(mHeld)) if (s) answer(s);
        mHeld.clear();
    }

private:
    void read(QTcpSocket *s)
    {
        QByteArray b = s->property("b").toByteArray() + s->readAll();
        s->setProperty("b", b);
        const int head = b.indexOf("\r\n\r\n");
        if (head < 0) return;
        int len = 0;
        for (const QByteArray &l : b.left(head).split('\n')) if (l.toLower().startsWith("content-length:")) len = l.mid(15).trimmed().toInt();
        if (b.size() < head + 4 + len) return;
        s->setProperty("b", QByteArray());
        bodies << QJsonDocument::fromJson(b.mid(head + 4, len)).object();
        s->setProperty("n", requests++);
        if (hold) mHeld << s; else answer(s);
    }
    void answer(QTcpSocket *s)
    {
        const int n = s->property("n").toInt();
        const Say r = script.isEmpty() ? Say{QStringLiteral("OK"), {}, {}, 200, {}} : script.at(qMin(n, int(script.size()) - 1));
        const bool stream = bodies.value(n)["stream"].toBool();
        QByteArray out, type = "application/json";
        if (r.status != 200) {
            out = compact({{"error", QJsonObject{{"message", r.error}}}});
        } else {
            QJsonArray calls;
            for (const auto &c : r.calls)
                calls << QJsonObject{{"index", calls.size()}, {"id", QStringLiteral("c%1_%2").arg(n).arg(calls.size())}, {"type", "function"},
                                     {"function", QJsonObject{{"name", c.first}, {"arguments", QString::fromUtf8(compact(c.second))}}}};
            QJsonObject m{{"role", "assistant"}, {"content", r.text}};
            if (!calls.isEmpty()) m["tool_calls"] = calls;
            if (!r.reasoning.isEmpty()) m["reasoning_content"] = r.reasoning;
            const QString fin = calls.isEmpty() ? QStringLiteral("stop") : QStringLiteral("tool_calls");
            const QJsonObject usage{{"prompt_tokens", 900}, {"completion_tokens", 40}, {"total_tokens", 940}};
            if (stream) {
                type = "text/event-stream";
                out = "data: " + compact({{"choices", arr({QJsonObject{{"index", 0}, {"delta", m}}})}}) + "\n\n";
                out += "data: " + compact({{"choices", arr({QJsonObject{{"index", 0}, {"delta", QJsonObject()}, {"finish_reason", fin}}})}, {"usage", usage}}) + "\n\ndata: [DONE]\n\n";
            } else {
                out = compact({{"choices", arr({QJsonObject{{"index", 0}, {"message", m}, {"finish_reason", fin}}})}, {"usage", usage}});
            }
        }
        s->write("HTTP/1.1 " + QByteArray::number(r.status) + " X\r\nContent-Type: " + type + "\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\nConnection: close\r\n\r\n" + out);
        s->flush();
        s->disconnectFromHost();
    }
    QTcpServer mSrv;
    QList<QPointer<QTcpSocket>> mHeld;
};

AiProviderProfile profile(const QString &url, int window = 128000)
{
    AiProviderProfile p;
    p.id = QStringLiteral("local_mock");
    p.displayName = QStringLiteral("Локальная модель");
    p.provider = AiProviderType::CustomOpenAi;
    p.baseUrl = url;
    p.model = QStringLiteral("qwen3-8b");
    p.supportsVision = false;
    p.contextWindowTokens = window;
    return p;
}

AiSettingsData settings(const AiProviderProfile &p)
{
    AiSettingsData s;
    s.profiles = {p};
    s.autoUpdateProjectKnowledge = false;
    s.maxAgentSteps = 20;
    return s;
}

// ---- what is on the screen ----------------------------------------------------------------------------------------------

double luminance(const QColor &c)
{
    auto ch = [](double v) { return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * ch(c.redF()) + 0.7152 * ch(c.greenF()) + 0.0722 * ch(c.blueF());
}
double contrast(const QColor &a, const QColor &b)
{
    const double x = luminance(a), y = luminance(b);
    return (qMax(x, y) + 0.05) / (qMin(x, y) + 0.05);
}

struct Seen {
    bool hint = false;
    QString type, text;
    QRect rect;
    double contrast = 21;
    QColor fg, bg;
    QString problem;
    bool enabled = true;
};

/// Background = most frequent colour of the area, text colour = the colour farthest from it.
void measure(const QImage &img, const QRect &logical, Seen &s)
{
    const qreal k = img.devicePixelRatio();
    const QRect r = QRect(QPointF(logical.topLeft() * k).toPoint(), (QSizeF(logical.size()) * k).toSize()).intersected(img.rect());
    if (r.width() < 3 || r.height() < 3) return;
    QHash<QRgb, int> n;
    for (int y = r.top(); y <= r.bottom(); ++y) for (int x = r.left(); x <= r.right(); ++x) ++n[img.pixel(x, y)];
    QRgb bg = 0;
    int best = 0;
    for (auto it = n.cbegin(); it != n.cend(); ++it) if (it.value() > best) { best = it.value(); bg = it.key(); }
    double far = 1;
    QRgb fg = bg;
    for (auto it = n.cbegin(); it != n.cend(); ++it) {
        const double c = contrast(QColor(it.key()), QColor(bg));
        if (c > far && it.value() >= 2) { far = c; fg = it.key(); }
    }
    s.contrast = far;
    s.fg = QColor(fg);
    s.bg = QColor(bg);
}

QString plain(QString t)
{
    if (Qt::mightBeRichText(t)) t = QTextDocumentFragment::fromHtml(t).toPlainText();
    return t.simplified();
}

/// Every piece of text a window shows, with its real colours.
QList<Seen> look(QWidget *w, QImage *out = nullptr)
{
    for (int i = 0; i < 3; ++i) { QApplication::sendPostedEvents(); QApplication::processEvents(); }
    const QImage img = w->grab().toImage().convertToFormat(QImage::Format_RGB32);
    if (out) *out = img;
    QList<Seen> all;
    for (QWidget *c : w->findChildren<QWidget *>()) {
        if (!c->isVisibleTo(w) || c->visibleRegion().isEmpty()) continue;
        QRect rect(c->mapTo(w, QPoint(0, 0)), c->size());
        Seen s;
        s.type = QString::fromLatin1(c->metaObject()->className());
        s.enabled = c->isEnabled();
        const QFontMetrics fm = c->fontMetrics();
        if (auto *l = qobject_cast<QLabel *>(c)) {
            s.text = plain(l->text());
            if (l->textFormat() == Qt::PlainText) s.text = l->text().simplified();
            if (s.text.isEmpty()) continue;
            if (!l->wordWrap() && l->sizeHint().width() > l->width() + 2) s.problem = QStringLiteral("CUT %1>%2").arg(l->sizeHint().width()).arg(l->width());
            if (l->wordWrap() && l->heightForWidth(l->width()) > l->height() + 3) s.problem = QStringLiteral("CUT-H %1>%2").arg(l->heightForWidth(l->width())).arg(l->height());
        } else if (auto *b = qobject_cast<QAbstractButton *>(c)) {
            s.text = b->text().remove('&').simplified();
            if (s.text.isEmpty()) continue;
            if (fm.horizontalAdvance(s.text) > b->width() - 2) s.problem = QStringLiteral("CUT %1>%2").arg(fm.horizontalAdvance(s.text)).arg(b->width());
        } else if (auto *e = qobject_cast<QLineEdit *>(c)) {
            s.text = e->text().isEmpty() ? e->placeholderText() : e->text();
            s.hint = e->text().isEmpty();
            if (s.text.isEmpty()) continue;
            if (e->text().isEmpty() && fm.horizontalAdvance(s.text) > e->width() - 6) s.problem = QStringLiteral("CUT-PH %1>%2").arg(fm.horizontalAdvance(s.text)).arg(e->width());
        } else if (auto *cb = qobject_cast<QComboBox *>(c)) {
            s.text = cb->currentText();
            if (s.text.isEmpty() || cb->isEditable()) continue;
            if (fm.horizontalAdvance(s.text) > cb->width() - 20) s.problem = QStringLiteral("CUT-CB %1>%2").arg(fm.horizontalAdvance(s.text)).arg(cb->width());
        } else if (auto *g = qobject_cast<QGroupBox *>(c)) {
            s.text = g->title();
            if (s.text.isEmpty()) continue;
            rect.setHeight(fm.height() + 4);
        } else if (auto *tb = qobject_cast<QTabBar *>(c)) {
            for (int i = 0; i < tb->count(); ++i) {
                Seen t = s;
                t.text = tb->tabText(i).remove('&');
                const QRect tr = tb->tabRect(i).translated(rect.topLeft());
                if (tr.right() > rect.right() + 2) t.problem = QStringLiteral("OUT");
                measure(img, tr.adjusted(4, 3, -4, -3).intersected(rect), t);
                t.rect = tr;
                all << t;
            }
            continue;
        } else if (auto *hv = qobject_cast<QHeaderView *>(c)) {
            if (hv->orientation() != Qt::Horizontal || !hv->model()) continue;
            for (int i = 0; i < hv->count(); ++i) {
                Seen t = s;
                t.text = hv->model()->headerData(i, Qt::Horizontal).toString();
                if (t.text.isEmpty() || hv->isSectionHidden(i)) continue;
                const QRect hr(rect.x() + hv->sectionViewportPosition(i), rect.y(), hv->sectionSize(i), rect.height());
                if (hv->fontMetrics().horizontalAdvance(t.text) > hv->sectionSize(i) - 4) t.problem = QStringLiteral("CUT-HD %1>%2").arg(hv->fontMetrics().horizontalAdvance(t.text)).arg(hv->sectionSize(i));
                measure(img, hr.adjusted(2, 2, -2, -2).intersected(rect), t);
                t.rect = hr;
                all << t;
            }
            continue;
        } else if (auto *te = qobject_cast<QTextEdit *>(c)) {
            Seen area;
            measure(img, QRect(te->viewport()->mapTo(w, QPoint(0, 0)), te->viewport()->size()), area);
            for (QTextBlock bl = te->document()->begin(); bl.isValid(); bl = bl.next()) {
                for (auto it = bl.begin(); !it.atEnd(); ++it) {
                    const QTextFragment f = it.fragment();
                    if (f.text().simplified().isEmpty()) continue;
                    QTextCursor cur(bl);
                    QColor bg = area.bg;
                    for (QTextFrame *fr = cur.currentFrame(); fr; fr = fr->parentFrame()) {
                        if (auto *t = qobject_cast<QTextTable *>(fr)) {
                            const QTextTableCell cell = t->cellAt(bl.position());
                            if (cell.isValid() && cell.format().background().style() != Qt::NoBrush) { bg = cell.format().background().color(); break; }
                        }
                        if (fr->frameFormat().background().style() != Qt::NoBrush) { bg = fr->frameFormat().background().color(); break; }
                    }
                    if (bl.blockFormat().background().style() != Qt::NoBrush) bg = bl.blockFormat().background().color();
                    if (f.charFormat().background().style() != Qt::NoBrush) bg = f.charFormat().background().color();
                    Seen t = s;
                    t.type = QStringLiteral("doc");
                    t.text = f.text().simplified();
                    t.fg = f.charFormat().foreground().style() != Qt::NoBrush ? f.charFormat().foreground().color() : te->palette().color(QPalette::Text);
                    t.bg = bg;
                    t.contrast = contrast(t.fg, bg);
                    all << t;
                }
            }
            continue;
        } else if (auto *v = qobject_cast<QAbstractItemView *>(c)) {
            const QAbstractItemModel *m = v->model();
            if (!m || qobject_cast<QHeaderView *>(c)) continue;
            for (int r = 0; r < qMin(m->rowCount(), 60); ++r) for (int k = 0; k < m->columnCount(); ++k) {
                const QModelIndex ix = m->index(r, k);
                Seen t = s;
                t.text = ix.data().toString().simplified();
                const QRect vr = v->visualRect(ix).intersected(v->viewport()->rect());
                if (t.text.isEmpty() || vr.isEmpty() || v->indexWidget(ix)) continue;
                t.rect = vr.translated(v->viewport()->mapTo(w, QPoint(0, 0)));
                measure(img, t.rect.adjusted(2, 2, -2, -2), t);
                all << t;
            }
            continue;
        } else {
            continue;
        }
        s.rect = rect;
        QRect vis = c->visibleRegion().boundingRect().translated(rect.topLeft());
        measure(img, rect.adjusted(2, 2, -2, -2).intersected(vis), s);
        if (!QRect(QPoint(0, 0), w->size()).contains(rect.center())) s.problem += QStringLiteral(" OUTSIDE");
        all << s;
    }
    return all;
}

QString gGallery;
QString gPrefix;

void shoot(QWidget *w, const QString &name)
{
    if (gGallery.isEmpty()) return;
    QImage img;
    const QList<Seen> all = look(w, &img);
    img.save(gGallery + '/' + gPrefix + name + ".png");
    QFile f(gGallery + '/' + gPrefix + name + ".txt");
    if (!f.open(QIODevice::WriteOnly)) return;
    const AiUiLintReport lint = AiUiGeometryLinter::auditWidget(w, name);
    for (const QString &i : lint.issues) f.write(("LINT " + i + '\n').toUtf8());
    QSet<QString> done;
    for (const Seen &s : all) {
        const QString line = QStringLiteral("%1\t%2%3\t%4/%5\t%6\t%7\n").arg(s.contrast, 0, 'f', 1).arg(s.type, s.enabled ? "" : "(off)", s.fg.name(), s.bg.name(), s.problem, s.text.left(400));
        if (!done.contains(line)) f.write(line.toUtf8());
        done.insert(line);
    }
    for (QWidget *c : w->findChildren<QWidget *>()) if (!c->toolTip().isEmpty() && c->isVisibleTo(w)) f.write(("TIP\t" + plain(c->toolTip()) + '\n').toUtf8());
}

template <class T> T *byText(QWidget *w, const QString &part)
{
    for (T *b : w->findChildren<T *>()) if (b->isVisibleTo(w) && b->text().contains(part)) return b;
    return nullptr;
}

bool waitIdle(AiChatSessionPane *pane, int ms = 60000) { return QTest::qWaitFor([&]() { return !pane->isBusy(); }, ms); }

} // namespace

class tst_AuditUi : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void gallery();
    void standardButtonsSpeakRussian();
    void closingDuringARunAsksFirst();
    void closingWithTypedTextAsksFirst();
    void typedTextSurvivesSessionAndThemeSwitch();
    void typedTextSurvivesManySessions();
    void newestMessageStaysInViewWhenPanelsAppear();
    void serverErrorSaysWhatToDo_data();
    void serverErrorSaysWhatToDo();
    void firstStartSaysHowToConnectAModel();
    void fileThatWasOnlyReadIsNotAResult();
    void draftIsShownUnderItsRealName();
    void failedStepIsNamedInPlainWords();
    void incompleteNoteStaysInTheReopenedSession();
    void modelTextIsNeverMarkup();
    void planReviewSpeaksTheLanguageOfTheUser();
    void textIsReadable_data();
    void textIsReadable();
    void controlsFitASmallScreen_data();
    void controlsFitASmallScreen();
    void focusIsVisible_data();
    void focusIsVisible();
    void settingsAreNotLostByEsc();
    void previewPaneFollowsTheTheme();
    void fileListHeadersAreRussian();
    void scheduleShowsWhyTheLastRunFailed();
    void damagedScheduleSaysWhatToDo();
    void quotationIsNotRawText();

private:
    std::unique_ptr<AiStandaloneMainWindow> window(Model &model, const QSize &size = QSize(1000, 650));
    void saveProfile(const AiProviderProfile &p);
    QString kit(const char *n) const { return mDir + '/' + QLatin1String(n); }
    QTemporaryDir mKit;
    std::unique_ptr<QTemporaryDir> mWork;
    QString mDir;
    AiAgentService mService;
};

void tst_AuditUi::saveProfile(const AiProviderProfile &p)
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(id.settingsOrg, id.settingsApp);
    AiSettingsDialog::saveProfilesToSettings(s, {p}, 0, -1);
    s.setValue("autoUpdateProjectKnowledge", false);
    s.sync();
}

void tst_AuditUi::initTestCase()
{
    gGallery = qEnvironmentVariable("AICORE_UI_GALLERY");
    gPrefix = qEnvironmentVariable("AICORE_UI_PREFIX");
    if (!gGallery.isEmpty()) QDir().mkpath(gGallery);
    // The fonts of the target system when a Windows disk is mounted, otherwise free fonts with Cyrillic and similar widths.
    bool real = false;
    for (const char *f : {"segoeui.ttf", "segoeuib.ttf", "segoeuii.ttf", "seguisb.ttf", "consola.ttf", "consolab.ttf", "seguiemj.ttf", "seguisym.ttf"})
        real = QFontDatabase::addApplicationFont(QStringLiteral("/mnt/c/Windows/Fonts/") + QLatin1String(f)) >= 0 || real;
    if (!real && !QFontDatabase::hasFamily("Segoe UI")) {
        QFont::insertSubstitution("Segoe UI", "Liberation Sans");
        QFont::insertSubstitution("Consolas", "Liberation Mono");
    }
    QApplication::setFont(QFont("Segoe UI", 9));
    QVERIFY(QFontMetrics(QApplication::font()).inFontUcs4(0x0416));
    AiStandaloneHostBridge::install();
    const QString home = QString::fromLocal8Bit(qgetenv("AUDIT_REAL_HOME"));
    const QString script = QFINDTESTDATA("scenario_kit.py");
    for (const QString &py : {qEnvironmentVariable("AUDIT_PYTHON_DXF", home + "/engicore-pdf-env/bin/python"),
                              qEnvironmentVariable("AUDIT_PYTHON", home + "/engicore-audit-tools/venv/bin/python")}) {
        if (!QFileInfo::exists(py)) QSKIP("no Python with the third-party libraries");
        QCOMPARE(QProcess::execute(py, {script, "make", mKit.path()}), 0);
    }
}

void tst_AuditUi::init()
{
    mWork = std::make_unique<QTemporaryDir>();
    mDir = QFileInfo(mWork->path()).canonicalFilePath();
    for (const QFileInfo &f : QDir(mKit.path()).entryInfoList(QDir::Files)) QFile::copy(f.filePath(), mDir + '/' + f.fileName());
}

void tst_AuditUi::gallery()
{
    if (gGallery.isEmpty()) QSKIP("AICORE_UI_GALLERY is not set");
    const bool dark = qEnvironmentVariableIntValue("AICORE_UI_DARK") > 0;
    const QStringList only = qEnvironmentVariable("AICORE_UI_ONLY").split(',', Qt::SkipEmptyParts);
    auto want = [&](const char *n) { return only.isEmpty() || only.contains(QLatin1String(n)); };
    AiStandaloneHostBridge::instance().setThemeMode(dark ? 2 : 1);
    const QSize small(1000, 650), big(1920, 1080);

    if (want("wizard")) {
        AiFirstRunWizard w;
        w.setLocalEndpoints("http://127.0.0.1:9", "http://127.0.0.1:9");
        w.show();
        w.startDiagnostics();
        w.detectAiBackends();
        QTest::qWait(3000);
        for (int i = 0; i < 3; ++i) { w.goToStep(i); shoot(&w, QStringLiteral("wizard%1").arg(i)); }
    }
    if (want("main")) {
        AiStandaloneMainWindow w;
        w.show();
        w.resize(small);
        QTest::qWait(600);
        shoot(&w, "main_empty_small");
        w.resize(big);
        QTest::qWait(100);
        shoot(&w, "main_empty_big");
    }
    Model model;
    saveProfile(profile(model.url()));
    const QString md = QStringLiteral("## Результат\nПосчитал **3 двери** в `plan.dxf`.\n\n| Марка | Кол-во | Примечание |\n|---|---|---|\n| ДВ-1 | 2 | по ГОСТ 475 |\n| ДВ-2 | 1 | — |\n\n"
                                      "- первый пункт списка\n- второй пункт\n\n```python\nprint('Привет')\n```\n> цитата из нормы\n\nСсылка: https://example.com. Условие a < b && c > d, тег <b>не жирный</b> и <script>alert(1)</script>.");
    if (want("chat")) {
        AiStandaloneMainWindow w;
        w.openInitialPaths({mDir, kit("plan.dxf")});
        w.show();
        w.resize(small);
        QTest::qWait(300);
        AiChatSessionPane *pane = w.chatDock()->activeSessionPane();
        QVERIFY(pane);
        model.requests = 0;
        model.bodies.clear();
        model.script = {{QStringLiteral("Читаю чертёж."), {{"extract_dwg_data", {{"file_path", kit("plan.dxf")}, {"entity_types", arr({"Insert"})}, {"group_by", arr({"block_name"})}}}}, QStringLiteral("Нужно посчитать блоки. Сначала прочитаю файл."), 200, {}},
                        {QString(), {{"read_document_content", {{"file_path", kit("missing.docx")}}}}, {}, 200, {}},
                        {md, {}, {}, 200, {}}};
        pane->submitPromptText(QStringLiteral("Посчитай <b>двери</b> в plan.dxf & сравни с ведомостью"), true);
        QVERIFY(waitIdle(pane));
        QTest::qWait(300);
        shoot(&w, "chat_answer_small");
        w.resize(big);
        QTest::qWait(200);
        shoot(&w, "chat_answer_big");
        // a write that needs approval
        model.requests = 0;
        model.bodies.clear();
        model.script = {{QString(), {{"build_excel_pro", {{"output_path", kit("bom.xlsx")}, {"title", "Ведомость"}, {"headers", arr({"Марка", "Кол-во"})}, {"rows", arr({arr({"ДВ-1", 2}), arr({"ДВ-2", 1})})}}}}, {}, 200, {}},
                        {QStringLiteral("Готово, ведомость сохранена в bom.xlsx, а отчёт в report.docx."), {}, {}, 200, {}}};
        pane->submitPromptText(QStringLiteral("Сделай ведомость bom.xlsx"), true);
        QVERIFY(waitIdle(pane));
        QTest::qWait(300);
        shoot(&w, "chat_plan_big");
        w.resize(small);
        QTest::qWait(200);
        shoot(&w, "chat_plan_small");
        // a held request: progress
        model.requests = 0;
        model.bodies.clear();
        model.hold = true;
        model.script = {{QStringLiteral("Ответ"), {}, {}, 200, {}}};
        pane->submitPromptText(QStringLiteral("Подробный вопрос"), true);
        QTest::qWait(1500);
        shoot(&w, "chat_busy_small");
        pane->stopExecution();
        QTest::qWait(500);
        shoot(&w, "chat_stopped_small");
        model.release();
        // server errors
        model.requests = 0;
        model.bodies.clear();
        model.script = {{QString(), {}, {}, 401, QStringLiteral("Incorrect API key provided")}};
        pane->submitPromptText(QStringLiteral("Ещё вопрос"), true);
        QVERIFY(waitIdle(pane, 120000));
        QTest::qWait(300);
        shoot(&w, "chat_error_small");
    }
    if (want("settings")) {
        AiSettingsData s = settings(profile(model.url()));
        AiSettingsDialog d(s);
        d.show();
        QTest::qWait(300);
        auto *tabs = d.findChild<QTabWidget *>();
        QVERIFY(tabs);
        for (int i = 0; i < tabs->count(); ++i) {
            tabs->setCurrentIndex(i);
            QTest::qWait(50);
            shoot(&d, QStringLiteral("settings%1").arg(i));
        }
        d.resize(d.minimumSizeHint().expandedTo(d.minimumSize()));
        QTest::qWait(50);
        tabs->setCurrentIndex(0);
        shoot(&d, "settings_min");
    }
    if (want("schedules")) {
        AiSchedulerManager sched;
        {
            AiSchedulesDialog d(&sched, dark);
            d.show();
            shoot(&d, "schedules_empty");
        }
        AiScheduledTask t;
        t.title = QStringLiteral("Ежедневная сверка комплекта чертежей раздела ЭОМ с ведомостью материалов заказчика");
        t.prompt = QStringLiteral("Проверь папку");
        t.cronExpr = QStringLiteral("0 9 * * 1-5");
        t.id = "a";
        AiScheduledTask t2 = t;
        t2.id = "b";
        t2.title = QStringLiteral("Отчёт");
        t2.enabled = false;
        t2.lastStatus = "error";
        t2.lastError = QStringLiteral("HTTP 401: Incorrect API key provided");
        sched.addTask(t);
        sched.addTask(t2);
        {
            AiSchedulesDialog d(&sched, dark);
            d.show();
            shoot(&d, "schedules_two");
        }
        AiScheduleEditDialog e(t, dark);
        e.show();
        shoot(&e, "schedule_edit");
    }
    if (want("tools")) {
        AiPromptLibraryDialog lib({{"x", "Проверка чертежа", "CAD", "Описание", "Текст <b>запроса</b>"}}, dark);
        lib.show();
        shoot(&lib, "library");
        AiStandaloneMainWindow w;
        w.show();
        auto dlg = [&](QWidget *tool, const char *name) {
            QVERIFY(tool);
            QTest::qWait(700);
            shoot(tool->window(), QLatin1String(name));
            tool->window()->close();
        };
        dlg(w.openChangeRegisterTool(), "register_empty");
        dlg(w.openSecurityAuditTool(), "security");
        dlg(w.openKnowledgeBrowserTool(), "knowledge");
        for (int i = 0; i < 4; ++i) dlg(w.openOfficeStudioTool(i), qPrintable(QStringLiteral("office%1").arg(i)));
        dlg(w.openIfc3dViewerTool(), "ifc_empty");
        dlg(w.openIfc3dViewerTool(kit("model.ifc")), "ifc_model");
        AiEvalRunConfig cfg;
        cfg.profile = profile(model.url());
        cfg.outputDir = mDir + "/eval";
        AiEvalDialog ev(&mService, cfg, nullptr, {cfg.profile}, 0);
        ev.show();
        QTest::qWait(500);
        auto *tabs = ev.findChild<QTabWidget *>();
        for (int i = 0; tabs && i < tabs->count(); ++i) { tabs->setCurrentIndex(i); shoot(&ev, QStringLiteral("eval%1").arg(i)); }
    }
    if (want("register")) {
        AiStandaloneMainWindow w;
        w.show();
        auto *r = w.openChangeRegisterTool();
        r->setPreviousFiles({kit("note.docx"), kit("loads.xlsx")});
        QFile bad(kit("broken.docx"));
        QVERIFY(bad.open(QIODevice::WriteOnly) && bad.write("PK not a zip"));
        bad.close();
        r->setCurrentFiles({kit("remarks.docx"), kit("loads.xlsx"), bad.fileName()});
        if (auto *b = byText<QPushButton>(r, QStringLiteral("Сформировать"))) b->click();
        QTest::qWait(3000);
        shoot(r->window(), "register_result");
    }
    if (want("preview")) {
        QImage pic(800, 500, QImage::Format_RGB32);
        pic.fill(Qt::darkCyan);
        pic.save(kit("pic.png"));
        QFile bad(kit("broken.pdf"));
        QVERIFY(bad.open(QIODevice::WriteOnly) && bad.write("%PDF-1.7 garbage"));
        bad.close();
        AiArtifactPreviewPane p;
        p.applyTheme(dark);
        p.resize(460, 640);
        p.show();
        shoot(&p, "preview_none");
        for (const char *n : {"plan.dxf", "vol1.pdf", "note.docx", "loads.xlsx", "pic.png", "broken.pdf", "missing.pdf"}) {
            p.showFile(kit(n));
            QTest::qWait(QLatin1String(n) == QLatin1String("plan.dxf") ? 6000 : 2500);
            shoot(&p, QStringLiteral("preview_") + QString(n).replace('.', '_'));
        }
    }
    if (want("plan")) {
        QList<AiStagedAction> acts;
        AiStagedAction a;
        a.id = "1";
        a.toolName = "build_excel_pro";
        a.summary = QStringLiteral("Создать ведомость bom.xlsx <b>не разметка</b>");
        a.arguments = QJsonObject{{"output_path", kit("bom.xlsx")}, {"headers", arr({"Марка", "Кол-во"})}, {"rows", arr({arr({"ДВ-1", 2})})}};
        AiStagedAction b;
        b.id = "2";
        b.toolName = "edit_word_document";
        b.summary = QStringLiteral("Исправить note.docx");
        b.baseFilePath = kit("note.docx");
        b.arguments = QJsonObject{{"file_path", kit("note.docx")}, {"output_path", kit("note_v2.docx")}, {"replacements", QJsonObject{{"42,5", "45,0"}}}};
        AiStagedAction c;
        c.id = "3";
        c.toolName = "run_autocad_script";
        c.summary = QStringLiteral("Выполнить скрипт");
        c.arguments = QJsonObject{{"file_path", kit("plan.dxf")}, {"script", "(command \"_LINE\")"}};
        c.blockReasons = QStringList{QStringLiteral("Проверка не пройдена: файл не создан")};
        acts << a << b << c;
        AiPlanReviewDialog d(&acts, dark, nullptr, &mService);
        d.show();
        QTest::qWait(1500);
        shoot(&d, "plan_review");
        auto *tabs = d.findChild<QTabWidget *>();
        for (int i = 1; tabs && i < tabs->count(); ++i) if (tabs->isTabVisible(i)) { tabs->setCurrentIndex(i); shoot(&d, QStringLiteral("plan_tab%1").arg(i)); }
        d.resize(1000, 650);
        QTest::qWait(100);
        shoot(&d, "plan_review_small");
    }
    if (want("paths")) {
        // settings: test of a connection
        const QList<Say> tests{{QString(), {}, {}, 401, "Incorrect API key provided"}, {QString(), {}, {}, 400, "m does not support tools"}, {QStringLiteral("OK"), {}, {}, 200, {}}};
        for (int i = 0; i < 4; ++i) {
            model.script = {tests.value(i, tests.last())};
            AiSettingsDialog d(settings(profile(i == 3 ? QStringLiteral("http://127.0.0.1:9/v1") : model.url(), i == 2 ? 4096 : 128000)));
            d.show();
            auto *b = d.findChild<QPushButton *>("aiSettingsTestConnectionBtn");
            if (auto *sa = qobject_cast<QScrollArea *>(b->window()->findChild<QScrollArea *>())) sa->ensureWidgetVisible(b);
            QTest::mouseClick(b, Qt::LeftButton);
            QTest::qWait(2500);
            shoot(&d, QStringLiteral("path_test%1").arg(i));
        }
        // confirmation of a script and an overwrite in the autonomous mode, then undo
        QTimer t;
        int n = 0;
        QObject::connect(&t, &QTimer::timeout, &t, [&]() {
            if (QWidget *d = QApplication::activeModalWidget()) {
                shoot(d, QStringLiteral("path_confirm%1").arg(n++));
                if (auto *m = qobject_cast<QMessageBox *>(d); m && m->button(QMessageBox::Yes)) m->button(QMessageBox::Yes)->click(); else d->close();
            }
        });
        t.start(50);
        AiSettingsData st = settings(profile(model.url()));
        AiChatSessionPane p(&mService, nullptr, st, dark, AiExecutionMode::Autonomous);
        p.attachLocalFolders({mDir});
        p.resize(700, 650);
        p.show();
        model.requests = 0;
        model.bodies.clear();
        model.script = {{QString(), {{"run_python_script", {{"script", "print(1)"}, {"purpose", "Проверка"}}}}, {}, 200, {}},
                        {QString(), {{"edit_word_document", {{"file_path", kit("note.docx")}, {"output_path", kit("note.docx")}, {"replacements", QJsonObject{{"42,5", "45,0"}}}}}}, {}, 200, {}},
                        {QString(), {{"compare_document_versions", {{"file_path_old", kit("note.docx")}, {"file_path_new", kit("remarks.docx")}}}}, {}, 200, {}},
                        {QString(), {{"ask_user_options", {{"question", "Какой <b>лист</b> править?"}, {"choices", arr({"Лист 1", "Лист 2"})}}}}, {}, 200, {}}};
        p.submitPromptText(QStringLiteral("Исправь мощность в note.docx"), true);
        QTRY_VERIFY(model.requests >= 1);
        waitIdle(&p);
        QTest::qWait(300);
        shoot(&p, "path_autonomous");
        if (p.undoLastTurnFilesButton()->isVisible()) QTest::mouseClick(p.undoLastTurnFilesButton(), Qt::LeftButton);
        QTest::qWait(300);
        shoot(&p, "path_undone");
        t.stop();
        // damaged schedules, list of sessions
        const QString data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDirIterator it(data, {"schedules.json"}, QDir::Files, QDirIterator::Subdirectories);
        QString file = it.hasNext() ? it.next() : QString();
        if (file.isEmpty()) {
            AiSchedulerManager m;
            AiScheduledTask x;
            x.title = "x";
            x.prompt = "x";
            x.cronExpr = "0 9 * * *";
            m.addTask(x);
            QDirIterator again(data, {"schedules.json"}, QDir::Files, QDirIterator::Subdirectories);
            file = again.hasNext() ? again.next() : QString();
        }
        QFile f(file);
        if (f.open(QIODevice::WriteOnly)) { f.write("{\"tasks\": [ broken"); f.close(); }
        AiSchedulerManager broken;
        AiSchedulesDialog sd(&broken, dark);
        sd.show();
        shoot(&sd, "path_damaged");
        AiSessionsSidebar bar;
        bar.setDarkTheme(dark);
        QList<AiSessionListItemData> items;
        for (int i = 0; i < 7; ++i) {
            AiSessionListItemData x;
            x.id = QString::number(i);
            x.title = QStringLiteral("Сверка комплекта чертежей раздела ЭОМ с ведомостью, вариант %1").arg(i);
            x.updatedAt = QDateTime::currentDateTime().addDays(-i);
            x.messageCount = i;
            x.isActiveSelected = i == 0;
            x.isRunning = i == 1;
            x.isWaitingPlan = i == 2;
            x.stagedCount = 2;
            x.isWaitingChoice = i == 3;
            x.hasUnread = i == 4;
            x.hasError = i == 5;
            items << x;
        }
        bar.setSessions(items);
        bar.resize(320, 560);
        bar.show();
        shoot(&bar, "path_sessions");
    }
    if (want("markup")) {
        QTimer::singleShot(8000, this, [&]() {
            if (QWidget *d = QApplication::activeModalWidget()) { shoot(d, "markup"); d->close(); }
        });
        AiDrawingMarkupSubmission sub;
        QString err;
        AiDrawingMarkupDialog::openForDrawing(kit("plan.dxf"), 0, "plan.dxf", QString(), mDir, dark, nullptr, sub, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
    }
}

std::unique_ptr<AiStandaloneMainWindow> tst_AuditUi::window(Model &model, const QSize &size)
{
    saveProfile(profile(model.url()));
    auto w = std::make_unique<AiStandaloneMainWindow>();
    w->openInitialPaths({mDir});
    w->resize(size);
    w->show();
    QTest::qWait(200);
    return w;
}

namespace {

QWidget *named(QWidget *w, const char *name) { return w->findChild<QWidget *>(QLatin1String(name)); }
QWidget *input(AiChatSessionPane *p) { return p->findChild<QWidget *>("aiComposerCard")->findChild<QPlainTextEdit *>(); }
QString typed(AiChatSessionPane *p) { return qobject_cast<QPlainTextEdit *>(input(p))->toPlainText(); }
QTextBrowser *transcript(AiChatSessionPane *p) { return p->findChild<QTextBrowser *>(); }

/// Types the question and presses Enter, as the user does.
void ask(AiChatSessionPane *p, const QString &text)
{
    auto *e = qobject_cast<QPlainTextEdit *>(input(p));
    e->setFocus();
    e->insertPlainText(text); // QTest types Latin letters only
    QTest::keyClick(e, Qt::Key_Return);
}

/// Answers the next question box and keeps what it said.
struct NextBox {
    QString text;
    QStringList buttons;
    int seen = 0;
    QTimer t;
    explicit NextBox(QMessageBox::StandardButton answer)
    {
        QObject::connect(&t, &QTimer::timeout, &t, [this, answer]() {
            auto *b = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!b) return;
            ++seen;
            text = plain(b->text() + ' ' + b->informativeText());
            buttons.clear();
            for (QAbstractButton *x : b->buttons()) buttons << x->text().remove('&');
            if (QAbstractButton *x = b->button(answer)) x->click(); else b->reject();
        });
        t.start(20);
    }
};

const QRegularExpression kCyr(QStringLiteral("[А-Яа-яЁё]"));

} // namespace

/// The interface is Russian only (README.en.md), so "Yes", "Cancel" and "Close" of the toolkit do not belong there.
void tst_AuditUi::standardButtonsSpeakRussian()
{
    QMessageBox b;
    b.setStandardButtons(QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel | QMessageBox::Save | QMessageBox::Close | QMessageBox::Open | QMessageBox::Discard | QMessageBox::Apply | QMessageBox::Retry);
    for (QAbstractButton *x : b.buttons()) QVERIFY2(x->text().contains(kCyr), qPrintable(x->text()));
    QDialogButtonBox d(QDialogButtonBox::Save | QDialogButtonBox::Cancel | QDialogButtonBox::Close);
    for (QAbstractButton *x : d.buttons()) QVERIFY2(x->text().contains(kCyr), qPrintable(x->text()));
}

void tst_AuditUi::closingDuringARunAsksFirst()
{
    Model model;
    auto w = window(model);
    AiChatSessionPane *p = w->chatDock()->activeSessionPane();
    model.hold = true;
    ask(p, QStringLiteral("Посчитай двери"));
    QTRY_VERIFY(p->isBusy() && model.requests == 1);
    {
        NextBox no(QMessageBox::No);
        w->close();
        QCOMPARE(no.seen, 1);
        QVERIFY2(no.text.contains(kCyr), qPrintable(no.text));
    }
    QVERIFY(w->isVisible());
    QVERIFY(p->isBusy()); // the run was not touched
    NextBox yes(QMessageBox::Yes);
    w->close();
    QVERIFY(!w->isVisible());
}

void tst_AuditUi::closingWithTypedTextAsksFirst()
{
    Model model;
    auto w = window(model);
    qobject_cast<QPlainTextEdit *>(input(w->chatDock()->activeSessionPane()))->insertPlainText(QStringLiteral("Длинное задание, которое набирали десять минут"));
    NextBox no(QMessageBox::No);
    w->close();
    QCOMPARE(no.seen, 1);
    QVERIFY(w->isVisible());
    no.t.stop();
    // nothing typed, nothing running: no question
    qobject_cast<QPlainTextEdit *>(input(w->chatDock()->activeSessionPane()))->clear();
    NextBox none(QMessageBox::No);
    w->close();
    QCOMPARE(none.seen, 0);
    QVERIFY(!w->isVisible());
}

void tst_AuditUi::typedTextSurvivesSessionAndThemeSwitch()
{
    Model model;
    auto w = window(model);
    AiChatSessionPane *a = w->chatDock()->activeSessionPane();
    const QString id = a->sessionId(), text = QStringLiteral("Черновик задания");
    model.hold = true;
    ask(a, QStringLiteral("Первый вопрос"));
    QTRY_VERIFY(a->isBusy());
    qobject_cast<QPlainTextEdit *>(input(a))->insertPlainText(text);
    AiStandaloneHostBridge::instance().setThemeMode(2);
    QTest::qWait(50);
    AiStandaloneHostBridge::instance().setThemeMode(1);
    QVERIFY(a->isBusy());
    QCOMPARE(typed(a), text);
    w->chatDock()->startNewSession();
    QTest::qWait(50);
    AiChatSessionPane *b = w->chatDock()->activeSessionPane();
    QVERIFY(b != a);
    qobject_cast<QPlainTextEdit *>(input(b))->insertPlainText(QStringLiteral("Второй черновик"));
    const QString idB = b->sessionId();
    w->chatDock()->revealSession(id);
    QTest::qWait(50);
    QCOMPARE(typed(w->chatDock()->activeSessionPane()), text);
    w->chatDock()->revealSession(idB);
    QTest::qWait(50);
    QCOMPARE(typed(w->chatDock()->activeSessionPane()), QStringLiteral("Второй черновик"));
    NextBox yes(QMessageBox::Yes);
    w->close();
}

/// Old idle sessions leave the memory; a text that was typed there but not sent has no other copy.
void tst_AuditUi::typedTextSurvivesManySessions()
{
    Model model;
    auto w = window(model);
    const QString id = w->chatDock()->activeSessionId();
    QPointer<AiChatSessionPane> first = w->chatDock()->activeSessionPane();
    ask(first, QStringLiteral("Вопрос"));
    QTRY_VERIFY(model.requests >= 1);
    QVERIFY(waitIdle(first));
    qobject_cast<QPlainTextEdit *>(input(first))->insertPlainText(QStringLiteral("Черновик"));
    for (int i = 0; i < 14; ++i) {
        w->chatDock()->startNewSession();
        AiChatSessionPane *p = w->chatDock()->activeSessionPane();
        const int before = model.requests;
        ask(p, QStringLiteral("Вопрос %1").arg(i));
        QTRY_VERIFY(model.requests > before);
        QVERIFY(waitIdle(p));
    }
    w->chatDock()->revealSession(id);
    QTest::qWait(50);
    QCOMPARE(typed(w->chatDock()->activeSessionPane()), QStringLiteral("Черновик"));
    NextBox yes(QMessageBox::Yes);
    w->close();
}

/// The plan bar, the result bar and a smaller window take height from the chat; the last lines must stay visible.
void tst_AuditUi::newestMessageStaysInViewWhenPanelsAppear()
{
    Model model;
    auto w = window(model, QSize(1300, 900));
    AiChatSessionPane *p = w->chatDock()->activeSessionPane();
    QString longText;
    for (int i = 0; i < 40; ++i) longText += QStringLiteral("Строка ответа %1\n\n").arg(i);
    model.script = {{longText, {}, {}, 200, {}},
                    {QString(), {{"build_excel_pro", {{"output_path", kit("bom.xlsx")}, {"headers", arr({"Марка"})}, {"rows", arr({arr({"ДВ-1"})})}}}}, {}, 200, {}},
                    {QStringLiteral("Черновик готов."), {}, {}, 200, {}}};
    ask(p, QStringLiteral("Вопрос"));
    QTRY_VERIFY(model.requests >= 1);
    QVERIFY(waitIdle(p));
    ask(p, QStringLiteral("Сделай ведомость bom.xlsx"));
    QTRY_VERIFY(model.requests >= 2);
    QVERIFY(waitIdle(p));
    QTest::qWait(300);
    QCOMPARE(p->stagedActionsCount(), 1);
    QScrollBar *sb = transcript(p)->verticalScrollBar();
    QVERIFY2(sb->maximum() - sb->value() <= 4, qPrintable(QStringLiteral("hidden below: %1 px").arg(sb->maximum() - sb->value())));
    w->resize(1000, 650);
    QTest::qWait(200);
    QVERIFY2(sb->maximum() - sb->value() <= 4, qPrintable(QStringLiteral("after resize: %1 px").arg(sb->maximum() - sb->value())));
    // a reader who scrolled up is left where he is
    sb->setValue(sb->maximum() / 3);
    const int at = sb->value();
    w->resize(1000, 700);
    QTest::qWait(100);
    QVERIFY(qAbs(sb->value() - at) < 5);
}

void tst_AuditUi::serverErrorSaysWhatToDo_data()
{
    QTest::addColumn<int>("status");
    QTest::addColumn<QString>("error");
    QTest::addColumn<QString>("advice");
    QTest::newRow("wrong key") << 401 << "Incorrect API key provided" << QStringLiteral("ключ");
    QTest::newRow("no access") << 403 << "Forbidden" << QStringLiteral("доступ");
    QTest::newRow("no money") << 402 << "Insufficient credits" << QStringLiteral("баланс");
    QTest::newRow("unknown model") << 404 << "The model `qwen3-8b` does not exist" << QStringLiteral("модел");
    QTest::newRow("server is off") << 0 << "" << QStringLiteral("запущен");
}

void tst_AuditUi::serverErrorSaysWhatToDo()
{
    QFETCH(int, status);
    QFETCH(QString, error);
    QFETCH(QString, advice);
    Model model;
    model.script = {{QString(), {}, {}, status, error}};
    AiProviderProfile pr = profile(status ? model.url() : QStringLiteral("http://127.0.0.1:9/v1"));
    AiChatSessionPane p(&mService, nullptr, settings(pr), false, AiExecutionMode::PlanStaging);
    p.show();
    ask(&p, QStringLiteral("Вопрос"));
    QTest::qWait(200);
    QVERIFY(waitIdle(&p, 120000));
    QTest::qWait(100);
    const QString all = transcript(&p)->toPlainText().section(QStringLiteral("Вопрос"), -1);
    QVERIFY2(all.contains(advice, Qt::CaseInsensitive), qPrintable(all.right(500)));
    QVERIFY2(all.contains(QStringLiteral("Настройк")), qPrintable(all.right(500)));
}

/// Without a model nothing works, so the first screen has to say so instead of an alarm about an overfilled context.
void tst_AuditUi::firstStartSaysHowToConnectAModel()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings(id.settingsOrg, id.settingsApp).clear();
    AiStandaloneMainWindow w;
    w.show();
    w.resize(1000, 650);
    QTest::qWait(300);
    AiChatSessionPane *p = w.chatDock()->activeSessionPane();
    const QString text = transcript(p)->toPlainText();
    QVERIFY2(text.contains(QStringLiteral("не подключена")) && text.contains(QStringLiteral("Настройки")), qPrintable(text.left(300)));
    QVERIFY2(!text.contains(QStringLiteral("Профиль: ·")), qPrintable(text.left(100)));
    for (const Seen &s : look(&w)) QVERIFY2(!s.text.contains(QRegularExpression("\\b(1[1-9]\\d|[2-9]\\d\\d)%")), qPrintable(s.text));
    // Enter without a model keeps the typed text and opens the settings
    bool opened = false;
    QTimer::singleShot(1500, &w, [&]() { if (QWidget *d = QApplication::activeModalWidget()) { opened = d->inherits("AiSettingsDialog"); d->close(); } });
    ask(p, QStringLiteral("Моё задание"));
    QTRY_VERIFY(opened);
    QCOMPARE(typed(p), QStringLiteral("Моё задание"));
    NextBox yes(QMessageBox::Yes);
    w.close();
}

void tst_AuditUi::fileThatWasOnlyReadIsNotAResult()
{
    Model model;
    auto w = window(model);
    AiChatSessionPane *p = w->chatDock()->activeSessionPane();
    model.script = {{QString(), {{"extract_dwg_data", {{"file_path", kit("plan.dxf")}, {"entity_types", arr({"Insert"})}}}}, {}, 200, {}}, {QStringLiteral("В чертеже 13 блоков."), {}, {}, 200, {}}};
    ask(p, QStringLiteral("Сколько блоков?"));
    QTRY_VERIFY(model.requests >= 1);
    QVERIFY(waitIdle(p));
    QTest::qWait(200);
    for (const Seen &s : look(w.get()))
        QVERIFY2(!(s.text.contains("plan.dxf") && (s.text.contains(QStringLiteral("Итог")) || s.text.contains(QStringLiteral("[результат]")))), qPrintable(s.text));
}

void tst_AuditUi::draftIsShownUnderItsRealName()
{
    Model model;
    auto w = window(model, QSize(1500, 900));
    AiChatSessionPane *p = w->chatDock()->activeSessionPane();
    model.script = {{QString(), {{"build_excel_pro", {{"output_path", kit("bom.xlsx")}, {"headers", arr({"Марка"})}, {"rows", arr({arr({"ДВ-1"})})}}}}, {}, 200, {}}, {QStringLiteral("Черновик готов."), {}, {}, 200, {}}};
    ask(p, QStringLiteral("Сделай ведомость bom.xlsx"));
    QTRY_VERIFY(model.requests >= 1);
    QVERIFY(waitIdle(p));
    QTest::qWait(1500);
    QVERIFY(!QFileInfo::exists(kit("bom.xlsx")));
    bool named = false;
    for (const Seen &s : look(w.get())) {
        QVERIFY2(!s.text.contains("bom_output_path"), qPrintable(s.type + ": " + s.text));
        named = named || s.text.contains("bom.xlsx");
        QVERIFY2(!(s.text.contains("bom.xlsx") && s.text.contains(QStringLiteral("Итог"))), qPrintable(s.text)); // it is not saved yet
    }
    QVERIFY(named);
    p->approveStagedActions({0});
    QTRY_VERIFY(QFileInfo::exists(kit("bom.xlsx")));
    QVERIFY(waitIdle(p));
    QTest::qWait(500);
    QString all;
    for (const Seen &s : look(w.get())) all += s.type + '\t' + s.text + '\n';
    QFile::remove(kit("bom.xlsx"));
    if (qEnvironmentVariableIsSet("DBGUI")) fprintf(stderr, "%s", qPrintable(all));
    QVERIFY2(!all.contains("bom_output_path"), qPrintable(all));
    auto *bar = p->findChild<QWidget *>("aiDeliverablesBar");
    QVERIFY(bar && bar->isVisible()); // now it is a result
    QVERIFY2(all.contains(QStringLiteral("Итог")) && !all.contains(QStringLiteral("Черновик ·")) && !all.contains(QStringLiteral("(черновик)")), qPrintable(all));
}

void tst_AuditUi::failedStepIsNamedInPlainWords()
{
    Model model;
    model.script = {{QString(), {{"read_document_content", {{"file_path", kit("missing.docx")}}}}, {}, 200, {}}, {QStringLiteral("Готово."), {}, {}, 200, {}}};
    AiSettingsData st = settings(profile(model.url()));
    AiChatSessionPane p(&mService, nullptr, st, false, AiExecutionMode::PlanStaging);
    p.attachLocalFolders({mDir});
    p.show();
    ask(&p, QStringLiteral("Прочитай missing.docx"));
    QTRY_VERIFY(model.requests >= 1);
    QVERIFY(waitIdle(&p));
    const QString all = transcript(&p)->toPlainText();
    QCOMPARE(all.count(QStringLiteral("Не выполнено")), 1);
    QVERIFY2(!all.contains("read_document_content"), qPrintable(all.right(400)));
    QVERIFY(all.contains("missing.docx"));
}

void tst_AuditUi::incompleteNoteStaysInTheReopenedSession()
{
    Model model;
    model.script = {{QString(), {{"read_document_content", {{"file_path", kit("missing.docx")}}}}, {}, 200, {}}, {QStringLiteral("Готово."), {}, {}, 200, {}}};
    QString id;
    {
        AiChatSessionPane p(&mService, nullptr, settings(profile(model.url())), false, AiExecutionMode::PlanStaging);
        p.attachLocalFolders({mDir});
        p.show();
        ask(&p, QStringLiteral("Прочитай missing.docx"));
        QTRY_VERIFY(model.requests >= 1);
        QVERIFY(waitIdle(&p));
        id = p.sessionId();
    }
    AiChatSessionPane again(&mService, nullptr, settings(profile(model.url())), false, AiExecutionMode::PlanStaging, id);
    again.show();
    QTest::qWait(100);
    const QString all = transcript(&again)->toPlainText();
    QCOMPARE(all.count(QStringLiteral("Не выполнено")), 1);
}

/// Text of a model, a file or the user is shown as it is, never interpreted.
void tst_AuditUi::modelTextIsNeverMarkup()
{
    const QString evil = QStringLiteral("Ведомость <b>жирно</b> <img src=x> & Ко");
    QList<AiStagedAction> acts;
    AiStagedAction a;
    a.id = "1";
    a.toolName = "build_excel_pro";
    a.summary = evil;
    a.arguments = QJsonObject{{"output_path", kit("bom.xlsx")}, {"title", evil}};
    acts << a;
    AiPlanReviewDialog d(&acts, false, nullptr, &mService);
    d.show();
    AiSchedulesPanel panel;
    AiScheduledTask t;
    t.id = "a";
    t.title = evil;
    t.prompt = evil;
    t.cronExpr = "0 9 * * *";
    panel.setSchedules({t});
    panel.show();
    AiSessionsSidebar bar;
    AiSessionListItemData item;
    item.id = "s";
    item.title = evil;
    item.liveSubtitle = evil;
    item.updatedAt = QDateTime::currentDateTime();
    bar.setSessions({item});
    bar.show();
    Model model;
    model.script = {{QString(), {{"ask_user_options", {{"question", evil}, {"choices", arr({"Лист 1", "Лист 2"})}}}}, {}, 200, {}}};
    AiChatSessionPane pane(&mService, nullptr, settings(profile(model.url())), false, AiExecutionMode::PlanStaging);
    pane.show();
    ask(&pane, QStringLiteral("Вопрос"));
    QTRY_VERIFY(pane.isWaitingUserChoice());
    QList<QWidget *> all{&d, &panel, &bar, &pane};
    for (QWidget *w : all) {
        int found = 0;
        for (QLabel *l : w->findChildren<QLabel *>()) {
            if (!l->text().contains(QStringLiteral("Ведомость"))) continue;
            ++found;
            const bool rich = l->textFormat() == Qt::RichText || (l->textFormat() == Qt::AutoText && Qt::mightBeRichText(l->text()));
            QVERIFY2(!rich || !l->text().contains("<b>жирно"), qPrintable(QLatin1String(w->metaObject()->className()) + QStringLiteral(": ") + l->text().left(200)));
        }
        QVERIFY2(found, w->metaObject()->className());
    }
}

void tst_AuditUi::planReviewSpeaksTheLanguageOfTheUser()
{
    QList<AiStagedAction> acts;
    AiStagedAction a;
    a.id = "1";
    a.toolName = "build_excel_pro";
    a.summary = QStringLiteral("Создать ведомость");
    a.arguments = QJsonObject{{"output_path", kit("bom.xlsx")}, {"headers", arr({"Марка"})}, {"rows", arr({arr({"ДВ-1"})})}};
    acts << a;
    AiPlanReviewDialog d(&acts, false, nullptr, &mService);
    d.show();
    QTest::qWait(200);
    for (const Seen &s : look(&d)) {
        for (const char *bad : {"ReadInput", "CreateTempFile", "Core v1", "output_path", "headers", "AiEditSelfVerificationGate"})
            QVERIFY2(!s.text.contains(QLatin1String(bad)), qPrintable(s.type + ": " + s.text));
    }
}

void tst_AuditUi::textIsReadable_data()
{
    QTest::addColumn<bool>("dark");
    QTest::newRow("light") << false;
    QTest::newRow("dark") << true;
}

/// WCAG 2.1 SC 1.4.3: 4.5:1. The colours come from the painted window; thin letters never reach their nominal colour on the
/// screen, so the paint gets a tolerance and the palette itself is checked exactly.
void tst_AuditUi::textIsReadable()
{
    QFETCH(bool, dark);
    const AiDialogPalette p = AiDialogTheme::palette(dark);
    QStringList bad;
    for (const auto &t : QList<QPair<const char *, QColor>>{{"textPrimary", p.textPrimary}, {"textSecondary", p.textSecondary}, {"textMuted", p.textMuted}, {"danger", p.danger}, {"success", p.success}, {"warn", p.warn}}) {
        for (const auto &b : QList<QPair<const char *, QColor>>{{"window", p.window}, {"sidebar", p.sidebar}, {"card", p.card}, {"inputBg", p.inputBg}}) {
            const double c = contrast(t.second, b.second);
            if (c < 4.5) bad << QStringLiteral("%1 on %2: %3").arg(QLatin1String(t.first), QLatin1String(b.first)).arg(c, 0, 'f', 2);
        }
    }
    AiStandaloneHostBridge::instance().setThemeMode(dark ? 2 : 1);
    Model model;
    auto w = window(model, QSize(1500, 900));
    AiChatSessionPane *pane = w->chatDock()->activeSessionPane();
    model.script = {{QStringLiteral("Читаю."), {{"extract_dwg_data", {{"file_path", kit("plan.dxf")}, {"entity_types", arr({"Insert"})}}}}, QStringLiteral("Мысль"), 200, {}},
                    {QString(), {{"read_document_content", {{"file_path", kit("missing.docx")}}}}, {}, 200, {}},
                    {QString(), {{"build_excel_pro", {{"output_path", kit("bom.xlsx")}, {"headers", arr({"Марка"})}, {"rows", arr({arr({"ДВ-1"})})}}}}, {}, 200, {}},
                    {QStringLiteral("Ответ `код`\n\n| А | Б |\n|---|---|\n| 1 | 2 |\n"), {}, {}, 200, {}}};
    ask(pane, QStringLiteral("Вопрос"));
    QTRY_VERIFY(model.requests >= 1);
    const bool idle = waitIdle(pane);
    QTest::qWait(500);
    AiSettingsDialog st(settings(profile(model.url())));
    st.show();
    AiScheduledTask t;
    t.id = "a";
    t.title = QStringLiteral("Задача");
    t.cronExpr = "0 9 * * *";
    AiScheduleEditDialog se(t, true, dark);
    se.show();
    for (QWidget *x : QList<QWidget *>{w.get(), &st, &se}) {
        for (const Seen &s : look(x)) {
            const double limit = s.type == "doc" ? 4.5 : 3.6;
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
            if (s.hint) continue; // Qt 6.4 draws hints of styled fields at half strength and knows no property to change it
#endif
            if (s.enabled && s.text.size() > 1 && s.contrast < limit) bad << QStringLiteral("%1 %2/%3 %4: %5").arg(s.contrast, 0, 'f', 2).arg(s.fg.name(), s.bg.name(), s.type, s.text.left(50));
        }
    }
    AiStandaloneHostBridge::instance().setThemeMode(1);
    NextBox yes(QMessageBox::Yes);
    w->close();
    QVERIFY(idle);
    bad.removeDuplicates();
    QVERIFY2(bad.isEmpty(), qPrintable('\n' + bad.join('\n')));
}

void tst_AuditUi::controlsFitASmallScreen_data()
{
    QTest::addColumn<QString>("name");
    for (const char *n : {"chat", "library", "settings", "schedule", "plan", "markup-open", "office", "register", "eval"}) QTest::newRow(n) << QString(n);
}

/// 1920x1080 at 200 % leaves 960x540 logical pixels: every control must keep its height and stay inside the window.
void tst_AuditUi::controlsFitASmallScreen()
{
    QFETCH(QString, name);
    const QSize room(940, 500); // minus task bar and title
    Model model;
    std::unique_ptr<QWidget> own;
    std::unique_ptr<AiStandaloneMainWindow> w;
    QWidget *d = nullptr;
    QList<AiStagedAction> acts;
    if (name == "chat" || name == "office" || name == "register") {
        w = window(model, name == "chat" ? QSize(1000, 650) : room);
        if (name == "chat") {
            w->previewFile(kit("plan.dxf"));
            QTest::qWait(1500);
            d = w.get();
        } else {
            d = (name == "office" ? static_cast<QWidget *>(w->openOfficeStudioTool(2)) : static_cast<QWidget *>(w->openChangeRegisterTool()))->window();
        }
    } else if (name == "library") {
        own = std::make_unique<AiPromptLibraryDialog>(QList<AiPromptLibraryDialog::BuiltInRef>{{"x", "Проверка", "CAD", "Описание", "Текст"}}, false);
    } else if (name == "settings") {
        own = std::make_unique<AiSettingsDialog>(settings(profile(model.url())));
    } else if (name == "schedule") {
        AiScheduledTask t;
        t.cronExpr = "0 9 * * *";
        own = std::make_unique<AiScheduleEditDialog>(t, true, false);
    } else if (name == "plan") {
        AiStagedAction a;
        a.id = "1";
        a.toolName = "build_excel_pro";
        a.summary = QStringLiteral("Создать ведомость");
        acts << a;
        own = std::make_unique<AiPlanReviewDialog>(&acts, false, nullptr, &mService);
    } else if (name == "eval") {
        AiEvalRunConfig cfg;
        cfg.profile = profile(model.url());
        cfg.outputDir = mDir + "/eval";
        own = std::make_unique<AiEvalDialog>(&mService, cfg, nullptr, QList<AiProviderProfile>{cfg.profile}, 0);
    } else {
        QSKIP("needs a rendered drawing, looked at in the gallery");
    }
    if (own) d = own.get();
    d->show();
    if (name != "chat") d->resize(room);
    QTest::qWait(200);
    QStringList bad;
    if (name != "chat" && (d->width() > 960 || d->height() > 540)) bad << QStringLiteral("window is at least %1x%2").arg(d->width()).arg(d->height());
    for (const QString &i : AiUiGeometryLinter::auditWidget(d, name).issues)
        if (!i.contains("aiPreviewStatusBtn") && !i.contains("x17]")) bad << i; // pills of the status bar are 17 px by design
    if (w) w->close();
    QVERIFY2(bad.isEmpty(), qPrintable('\n' + bad.join('\n')));
}

void tst_AuditUi::focusIsVisible_data() { textIsReadable_data(); }

/// WCAG 2.1 SC 2.4.7: who works with the keyboard must see which button is active.
void tst_AuditUi::focusIsVisible()
{
    QFETCH(bool, dark);
    AiStandaloneHostBridge::instance().setThemeMode(dark ? 2 : 1);
    AiSettingsDialog d(settings(profile("http://127.0.0.1:9/v1")));
    d.show();
    d.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&d));
    QStringList bad;
    int n = 0;
    for (QAbstractButton *b : d.findChildren<QAbstractButton *>()) {
        if (!b->isVisibleTo(&d) || !b->isEnabled() || b->visibleRegion().isEmpty() || !(b->focusPolicy() & Qt::TabFocus)) continue;
        d.setFocus();
        QApplication::processEvents();
        const QImage off = b->grab().toImage();
        b->setFocus(Qt::TabFocusReason);
        QApplication::processEvents();
        const QImage on = b->grab().toImage();
        b->clearFocus();
        ++n;
        if (on == off) bad << (b->text().isEmpty() ? b->toolTip() : b->text());
    }
    AiStandaloneHostBridge::instance().setThemeMode(1);
    QVERIFY(n > 3);
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join(" | ")));
}

void tst_AuditUi::settingsAreNotLostByEsc()
{
    AiSettingsDialog d(settings(profile("http://127.0.0.1:9/v1")));
    d.show();
    auto *key = d.findChild<QLineEdit *>("aiSettingsApiKeyEdit");
    QVERIFY(key);
    key->setFocus();
    QTest::keyClicks(key, "sk-typed-by-hand");
    {
        NextBox no(QMessageBox::No);
        QTest::keyClick(&d, Qt::Key_Escape);
        QCOMPARE(no.seen, 1);
    }
    QVERIFY(d.isVisible());
    QCOMPARE(key->text(), QStringLiteral("sk-typed-by-hand"));
    NextBox yes(QMessageBox::Yes);
    QTest::keyClick(&d, Qt::Key_Escape);
    QVERIFY(!d.isVisible());
    yes.t.stop();
    AiSettingsDialog same(settings(profile("http://127.0.0.1:9/v1")));
    same.show();
    NextBox none(QMessageBox::No);
    QTest::keyClick(&same, Qt::Key_Escape);
    QCOMPARE(none.seen, 0); // nothing changed, nothing to ask
    QVERIFY(!same.isVisible());
}

void tst_AuditUi::previewPaneFollowsTheTheme()
{
    AiStandaloneHostBridge::instance().setThemeMode(2);
    Model model;
    auto w = window(model);
    w->previewFile(kit("vol1.pdf"));
    QTest::qWait(300);
    QStringList bad;
    for (QAbstractButton *b : w->previewPane()->findChildren<QAbstractButton *>()) {
        if (!b->isVisibleTo(w.get())) continue;
        Seen s;
        measure(b->grab().toImage().convertToFormat(QImage::Format_RGB32), b->rect(), s);
        if (s.bg.lightness() > 128) bad << (b->text().isEmpty() ? b->toolTip() : b->text());
    }
    AiStandaloneHostBridge::instance().setThemeMode(1);
    w->close();
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join(" | ")));
}

void tst_AuditUi::fileListHeadersAreRussian()
{
    Model model;
    auto w = window(model);
    const auto *tree = w->workspaceExplorer()->findChild<QTreeView *>();
    QVERIFY(tree);
    for (int i = 0; i < 2; ++i) {
        const QString text = tree->model()->headerData(i, Qt::Horizontal).toString();
        QVERIFY2(text.contains(kCyr), qPrintable(text));
    }
    w->close();
}

void tst_AuditUi::scheduleShowsWhyTheLastRunFailed()
{
    AiScheduledTask t;
    t.id = "a";
    t.title = QStringLiteral("Отчёт");
    t.cronExpr = "0 9 * * *";
    t.enabled = false;
    t.lastStatus = "error";
    t.lastRunAt = QDateTime::currentDateTime();
    t.lastError = QStringLiteral("Сервер модели не отвечает");
    AiSchedulesPanel p;
    p.setSchedules({t});
    p.resize(560, 300);
    p.show();
    QString all;
    for (const Seen &s : look(&p)) all += s.text + '\n';
    QVERIFY2(all.contains(t.lastError), qPrintable(all));
}

void tst_AuditUi::damagedScheduleSaysWhatToDo()
{
    QTemporaryDir t;
    QFile f(t.filePath("s.json"));
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write("{\"schedules\": [{") > 0);
    f.close();
    AiSchedulerManager m(nullptr, f.fileName());
    m.load();
    QVERIFY(!m.loadError().isEmpty());
    AiSchedulesDialog d(&m, false);
    d.show();
    QString all;
    for (const Seen &s : look(&d)) all += s.text + '\n';
    QVERIFY2(all.contains(QStringLiteral("Перезапустите")) && !all.contains(QStringLiteral("Нет запланированных задач")), qPrintable(all));
}

void tst_AuditUi::quotationIsNotRawText()
{
    const auto plain = [](const char *md) { return QTextDocumentFragment::fromHtml(AiTranscriptRenderer::formatMarkdownToHtml(QString::fromUtf8(md), false)).toPlainText(); };
    QVERIFY(!plain("> Толщина стены по СП").contains('>'));
    QVERIFY(plain("> 100 мм").contains('>')); // a condition keeps its sign
    QVERIFY(plain(">= 100 мм").contains(">="));
}

int main(int argc, char **argv)
{
    // Nothing of the real user: settings, sessions and keys live in a temporary folder.
    QTemporaryDir home;
    qputenv("AUDIT_REAL_HOME", qgetenv("HOME"));
    for (const char *v : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"}) qputenv(v, home.path().toLocal8Bit());
    QApplication app(argc, argv);
#ifdef Q_OS_WIN
    // Windows ignores the variables above: other names and the test folders keep away from the data of the user.
    QStandardPaths::setTestModeEnabled(true);
    app.setApplicationName("Ui");
    app.setOrganizationName("EngiCoreAudit");
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).removeRecursively();
#else
    app.setApplicationName("AiEngineer");
    app.setOrganizationName("AiCore");
#endif
    tst_AuditUi t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_AuditUi.moc"
