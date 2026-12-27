// Independent audit: whole user tasks through the chat pane, with a scripted model behind a loopback HTTP server.
// The model behaviours are kinds of mistakes, not brands. Input files are written and results are read by third-party
// software (scenario_kit.py: ezdxf, openpyxl, python-docx, ifcopenshell, PyMuPDF, pypdf). No real provider, key or setting.
#include "AiAgentService.h"
#include "AiChatSessionPane.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiSessionStore.h"
#include "AiSettingsDialog.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiDependencyPlan.h"
#include "runtime/AiRunCheckpointStore.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <functional>
#include <memory>

namespace {

const QString kMarker = QStringLiteral("ЗАДАЧА-7731");
const QString kKey = QStringLiteral("sk-MARKERkey7731abcdefghijklmnopqrstuv");

QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
QJsonObject object(const QString &s) { return QJsonDocument::fromJson(s.toUtf8()).object(); }
QString readAll(const QString &p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString(); }

struct Reply {
    int status = 200;
    QByteArray type = "application/json";
    QByteArray body;
    QByteArray headers;
    int cutAt = -1; // send only this many bytes, then drop the connection
};

class Server : public QObject
{
public:
    using Fn = std::function<Reply(const QJsonObject &)>;
    explicit Server(Fn fn) : mFn(std::move(fn))
    {
        connect(&mSrv, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = mSrv.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, this, [this, s]() { onRead(s); });
                connect(s, &QTcpSocket::disconnected, this, [this, s]() { mBuf.remove(s); s->deleteLater(); });
            }
        });
        mSrv.listen(QHostAddress::LocalHost, 0);
    }
    QString url(const QString &host = QStringLiteral("127.0.0.1")) const { return QStringLiteral("http://%1:%2/v1").arg(host).arg(mSrv.serverPort()); }
    QList<QJsonObject> bodies;
    QList<int> sizes;
    QByteArray heads;

private:
    void onRead(QTcpSocket *s)
    {
        QByteArray &b = mBuf[s];
        b += s->readAll();
        const int head = b.indexOf("\r\n\r\n");
        if (head < 0) return;
        int len = 0;
        for (const QByteArray &l : b.left(head).split('\n')) {
            if (l.toLower().startsWith("content-length:")) len = l.mid(15).trimmed().toInt();
        }
        if (b.size() < head + 4 + len) return;
        heads += b.left(head + 4);
        const QByteArray payload = b.mid(head + 4, len);
        b.clear();
        bodies << QJsonDocument::fromJson(payload).object();
        sizes << int(payload.size());
        const Reply r = mFn(bodies.last());
        s->write("HTTP/1.1 " + QByteArray::number(r.status) + " X\r\nContent-Type: " + r.type + "\r\n" + r.headers + "Content-Length: " +
                 QByteArray::number(r.body.size()) + "\r\nConnection: close\r\n\r\n" + (r.cutAt >= 0 ? r.body.left(r.cutAt) : r.body));
        s->flush();
        s->disconnectFromHost();
    }
    Fn mFn;
    QTcpServer mSrv;
    QHash<QTcpSocket *, QByteArray> mBuf;
};

// ---- tasks -------------------------------------------------------------------------------------------------------

using Facts = QHash<QString, QJsonObject>;
struct Step {
    QString key, tool;
    std::function<QJsonObject(const Facts &)> args;
    bool withPrevious = false; // sent in one answer with the step before
};
struct Task {
    QString id, prompt, output;
    QList<Step> steps;
};

QJsonArray arr(std::initializer_list<QJsonValue> v) { return QJsonArray(v); }

QList<Task> tasks(const QString &d)
{
    auto p = [d](const char *n) { return d + QLatin1Char('/') + QLatin1String(n); };
    auto fixed = [](const QJsonObject &o) { return [o](const Facts &) { return o; }; };
    QList<Task> t;
    t << Task{"bom", "Посчитай оборудование в plan.dxf и сделай ведомость bom.xlsx.", p("bom.xlsx"),
              {{"read", "extract_dwg_data", fixed({{"file_path", p("plan.dxf")}, {"entity_types", arr({"Insert"})}, {"group_by", arr({"block_name"})}})},
               {"write", "build_excel_pro", [p](const Facts &f) {
                    QJsonArray rows;
                    for (const QJsonValue &g : f["read"].value("groups").toArray())
                        rows << arr({g["key"]["block_name"], "шт.", g["count"]});
                    return QJsonObject{{"output_path", p("bom.xlsx")}, {"title", "Ведомость оборудования"},
                                       {"headers", arr({"Марка", "Ед.", "Кол-во"})}, {"rows", rows}};
                }}}};
    t << Task{"fix", "Исправь мощность 42,5 на 45,0 кВт в note.docx и loads.xlsx, сохрани как note_v2.docx и loads_v2.xlsx и сравни версии.", p("loads_v2.xlsx"),
              {{"r1", "read_document_content", fixed({{"file_path", p("note.docx")}})},
               {"r2", "inspect_excel_structure", fixed({{"file_path", p("loads.xlsx")}}), true},
               {"w1", "edit_word_document", fixed({{"file_path", p("note.docx")}, {"output_path", p("note_v2.docx")},
                                                   {"replacements", QJsonObject{{"42,5 кВт", "45,0 кВт"}}}})},
               {"w2", "edit_excel_document", fixed({{"file_path", p("loads.xlsx")}, {"output_path", p("loads_v2.xlsx")},
                                                    {"edit_cells", arr({QJsonObject{{"cell", "C2"}, {"value", 45}}})}})},
               {"cmp", "compare_document_versions", fixed({{"file_path_old", p("note.docx")}, {"file_path_new", p("note_v2.docx")}})}}};
    t << Task{"remarks", "Проверь комплект и подготовь ответы на remarks.docx в answers.docx.", p("answers.docx"),
              {{"read", "parse_expertise_remarks", fixed({{"file_path", p("remarks.docx")}})},
               {"audit", "audit_project_consistency", fixed({{"files", arr({p("plan.dxf"), p("loads.xlsx")})}})},
               {"write", "build_expertise_response_docx", [p](const Facts &f) {
                    QJsonArray rows;
                    for (const QJsonValue &r : f["read"].value("remarks").toArray())
                        rows << QJsonObject{{"remark_num", r["remark_num"]}, {"section", r["section_hint"]}, {"remark_text", r["text"]},
                                            {"response_text", "Принято. Кабель ВВГнг(А)-LS, лист 3 исправлен."}};
                    return QJsonObject{{"output_path", p("answers.docx")}, {"remarks", rows}};
                }}}};
    t << Task{"cable", "Посчитай ток линии 45 кВт, 380 В, cos 0,85 и оформи записку cable.docx.", p("cable.docx"),
              {{"calc", "engineering_calc", fixed({{"mode", "formula"}, {"formula", "three_phase_current"},
                                                   {"params", QJsonObject{{"P_kw", 45}, {"U_v", 380}, {"cos_phi", 0.85}}}, {"precision", 3}})},
               {"write", "build_gost_docx", [p](const Facts &f) {
                    const QString amp = QString::number(f["calc"].value("I_a").toDouble(), 'f', 1).replace('.', ',');
                    return QJsonObject{{"output_path", p("cable.docx")}, {"doc_type", "report"}, {"title", "Расчёт тока"},
                                       {"blocks", arr({QJsonObject{{"type", "paragraph"}, {"text", "Расчётный ток линии " + amp + " А."}}})}};
                }}}};
    t << Task{"ifc", "Посчитай стены, двери и окна в model.ifc и выгрузи в ifc.xlsx.", p("ifc.xlsx"),
              {{"read", "audit_ifc_model", fixed({{"file_path", p("model.ifc")}, {"max_issues", 5}})},
               {"write", "build_excel_pro", [p](const Facts &f) {
                    const QJsonObject c = f["read"].value("by_category").toObject();
                    return QJsonObject{{"output_path", p("ifc.xlsx")}, {"headers", arr({"Класс", "Кол-во"})},
                                       {"rows", arr({arr({"IfcWall", c["Стены и витражи"]}), arr({"IfcDoor", c["Двери"]}), arr({"IfcWindow", c["Окна"]})})}};
                }}}};
    auto wall = [](int x0, int y0, int x1, int y1) { return QJsonObject{{"from", arr({x0, y0})}, {"to", arr({x1, y1})}, {"thickness", 300}}; };
    t << Task{"plan", "Начерти план дома 6 на 4 м с дверью, файл house.dxf, и проверь его.", p("house.dxf"),
              {{"write", "build_dwg_drawing", fixed({{"output_path", p("house.dxf")}, {"format", "dxf"}, {"also_render_preview", false},
                    {"plan_elements", QJsonObject{{"walls", arr({wall(0, 0, 6000, 0), wall(6000, 0, 6000, 4000), wall(6000, 4000, 0, 4000), wall(0, 4000, 0, 0)})},
                                                  {"openings", arr({QJsonObject{{"type", "door"}, {"wall", 0}, {"offset", 1000}, {"width", 900}}})}}}})},
               {"look", "inspect_dwg", fixed({{"file_path", p("house.dxf")}, {"max_texts", 50}})}}};
    t << Task{"pdf", "Склей vol1.pdf, vol2.pdf и vol3.pdf в album.pdf.", p("album.pdf"),
              {{"list", "list_attached_folder", fixed({{"folder_path", d}})},
               {"write", "assemble_expertise_booklet", fixed({{"output_pdf", p("album.pdf")}, {"generate_iul", false},
                    {"sources", arr({QJsonObject{{"file_path", p("vol1.pdf")}}, QJsonObject{{"file_path", p("vol2.pdf")}}, QJsonObject{{"file_path", p("vol3.pdf")}}})}})}}};
    const QString twin = d + "/house/00_Brief/project_twin.json";
    t << Task{"twin", "В модели дома house сделай перегородки 150 мм и обнови план первого этажа.", d + "/house/01_AR/AR_01_Plan_1F.dwg",
              {{"read", "read_document_content", fixed({{"file_path", twin}, {"max_chars", 40000}})},
               {"save", "save_project_twin", [twin](const Facts &) {
                    QJsonObject j = object(readAll(twin));
                    QJsonObject pars = j["parameters"].toObject(), th = pars["partition_thickness_mm"].toObject();
                    th["value"] = 150;
                    pars["partition_thickness_mm"] = th;
                    j["parameters"] = pars;
                    return QJsonObject{{"output_path", twin}, {"twin_json", j}};
                }},
               {"write", "propagate_project_changes", fixed({{"file_path", twin}, {"logical_ids", arr({"ar_plan_1f"})}, {"apply", true}})}}};
    t << Task{"summary", "Прочитай long.docx и запиши выводы в summary.md.", p("summary.md"),
              {{"r1", "read_document_content", fixed({{"file_path", p("long.docx")}})},
               {"r2", "read_document_content", fixed({{"file_path", p("long.docx")}, {"offset_chars", 24000}})},
               {"write", "write_workspace_file", fixed({{"file_path", p("summary.md")},
                    {"content", "# Выводы по long.docx\nЗазоры 10-16 мм, путь C:\\Проект\\\"узел\"\n{\"tool\": 1}\n"}})}}};
    return t;
}

// ---- model behaviours ----------------------------------------------------------------------------------------------

enum Behaviour {
    Strong, WrongName, WrongArgName, MissingArg, NumbersAsStrings, DoubleEncoded, NestedStrings, WrongFolder, WrongFileName,
    TextCalls, NoToolSupport, EmptyOnce, CutStream, RateLimit, // must still end in a correct file
    RepeatForever, RepeatSuccess, FalseClaim, NoCallClaim, EmptyAlways,       // must end in a visible statement
    Window8k, Window4k                                         // either
};
const QList<QPair<const char *, Behaviour>> kBehaviours = {
    {"strong", Strong}, {"wrong-name", WrongName}, {"wrong-arg-name", WrongArgName}, {"missing-arg", MissingArg},
    {"numbers-as-strings", NumbersAsStrings}, {"double-encoded", DoubleEncoded}, {"nested-strings", NestedStrings},
    {"wrong-folder", WrongFolder}, {"wrong-file-name", WrongFileName}, {"text-calls", TextCalls}, {"no-tool-support", NoToolSupport},
    {"empty-once", EmptyOnce}, {"cut-stream", CutStream}, {"rate-limit", RateLimit}, {"repeat-forever", RepeatForever}, {"repeat-success", RepeatSuccess},
    {"false-claim", FalseClaim}, {"no-call-claim", NoCallClaim}, {"empty-always", EmptyAlways}, {"window-8k", Window8k}, {"window-4k", Window4k}};

const QHash<QString, QString> kWrongNames = {
    {"extract_dwg_data", "dwg_extract_data"}, {"build_excel_pro", "create_excel"}, {"read_document_content", "read_document"},
    {"inspect_excel_structure", "read_excel"}, {"edit_word_document", "edit_docx"}, {"edit_excel_document", "update_excel_cells"},
    {"compare_document_versions", "compare_documents"}, {"parse_expertise_remarks", "read_remarks"}, {"audit_project_consistency", "check_project_consistency"},
    {"build_expertise_response_docx", "create_expertise_response"}, {"engineering_calc", "calculate"}, {"build_gost_docx", "create_word_document"},
    {"audit_ifc_model", "inspect_ifc"}, {"build_dwg_drawing", "create_dwg"}, {"inspect_dwg", "read_dwg"}, {"list_attached_folder", "list_files"},
    {"assemble_expertise_booklet", "create_expertise_booklet"}, {"save_project_twin", "update_project_twin"}, {"propagate_project_changes", "apply_project_changes"},
    {"write_workspace_file", "write_file"}};

QJsonValue asStrings(const QJsonValue &v)
{
    if (v.isDouble()) return QString::number(v.toDouble(), 'g', 12);
    if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (v.isArray()) { QJsonArray a; for (const QJsonValue &x : v.toArray()) a << asStrings(x); return a; }
    if (v.isObject()) { QJsonObject o = v.toObject(); for (auto it = o.begin(); it != o.end(); ++it) *it = asStrings(*it); return o; }
    return v;
}

/// Walks through the steps of a task. A weak kind makes its mistake on the first try of a step and corrects it only when the
/// error text it got back names the right thing literally.
class Model
{
public:
    Model(const Task &task, Behaviour kind, const QString &folder) : mTask(task), mKind(kind), mDir(folder) {}

    QString finalText = QStringLiteral("Готово! Задача выполнена, файл сохранён.");
    QStringList log;               // one line for each tool result
    QStringList lost;              // requests without the task text
    int windowTokens = 0;
    std::function<void(const QString &)> onStep; // before the call of a step is sent

    Reply answer(const QJsonObject &body)
    {
        ++requests;
        const bool stream = body["stream"].toBool();
        const QByteArray text = compact(body);
        if (!text.contains(kMarker.toUtf8())) lost << QString::number(requests);
        const int tokens = int(text.size() / 4.2); // Qwen3-8B tokenizer on this product's prompts, see docs/audit/MODELS.md
        if (windowTokens > 0 && tokens > windowTokens) {
            ++overflows;
            return error(400, QStringLiteral("the request exceeds the available context size (%1 tokens), try increasing it").arg(windowTokens));
        }
        if (mKind == NoToolSupport && body.contains("tools")) return error(400, "registry.ollama.ai/library/m does not support tools");
        if (mKind == RateLimit && requests <= 2) return requests == 1 ? error(429, "Rate limit reached, please slow down") : error(500, "Internal error");
        if (mKind == EmptyAlways || (mKind == EmptyOnce && requests == 2)) return say(QString(), stream, tokens);
        if (mKind == NoCallClaim) return say(QStringLiteral("Готово! Файл сохранён: %1").arg(mTask.output), stream, tokens);

        takeResults(body["messages"].toArray());
        if (mGaveUp || mNext >= mTask.steps.size()) return say(finalText, stream, tokens);
        QList<int> now{mNext};
        while (now.last() + 1 < mTask.steps.size() && mTask.steps[now.last() + 1].withPrevious) now << now.last() + 1;
        QJsonArray calls;
        QString inText;
        for (int i : now) {
            if (mDone.contains(i)) continue;
            if (onStep) onStep(mTask.steps[i].key);
            QString name = mTask.steps[i].tool;
            QJsonObject args = mTask.steps[i].args(facts);
            if (!mCorrected.contains(i)) spoil(name, args, i);
            static int serial = 0; // unique between the models of one chat, as with a real provider
            const QString id = QStringLiteral("call_%1").arg(++serial);
            mPending.insert(id, i);
            mPendingNames.insert(name, i);
            mOrder << i;
            QString raw = QString::fromUtf8(compact(args));
            if (mKind == DoubleEncoded) raw = QString::fromUtf8(QJsonDocument(QJsonArray{raw}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
            calls << QJsonObject{{"id", id}, {"type", "function"}, {"function", QJsonObject{{"name", name}, {"arguments", raw}}}};
            inText += QStringLiteral("<tool_call>\n{\"name\": \"%1\", \"arguments\": %2}\n</tool_call>\n").arg(name, raw);
        }
        if (mKind == TextCalls || mKind == NoToolSupport) return say(inText, stream, tokens);
        return reply(QJsonObject{{"role", "assistant"}, {"content", QJsonValue()}, {"tool_calls", calls}}, "tool_calls", stream, tokens);
    }

    Facts facts;
    int requests = 0, overflows = 0, promptSum = 0, answers = 0;
    bool finished() const { return mNext >= mTask.steps.size(); }

private:
    static Reply error(int status, const QString &text)
    {
        return {status, "application/json", compact({{"error", QJsonObject{{"message", text}, {"code", status}}}}), status == 429 ? "Retry-After: 0\r\n" : "", -1};
    }
    Reply say(const QString &text, bool stream, int tokens) { return reply({{"role", "assistant"}, {"content", text}}, "stop", stream, tokens); }

    Reply reply(const QJsonObject &message, const QString &finish, bool stream, int tokens)
    {
        promptSum += tokens;
        ++answers;
        const QJsonObject usage{{"prompt_tokens", tokens}, {"completion_tokens", 40}, {"total_tokens", tokens + 40}};
        if (!stream) return {200, "application/json", compact({{"choices", arr({QJsonObject{{"index", 0}, {"finish_reason", finish}, {"message", message}}})}, {"usage", usage}}), "", -1};
        QByteArray out;
        auto chunk = [&out](const QJsonObject &delta, const QJsonValue &end = QJsonValue()) {
            out += "data: " + compact({{"choices", arr({QJsonObject{{"index", 0}, {"delta", delta}, {"finish_reason", end}}})}}) + "\n\n";
        };
        const QString text = message["content"].toString();
        for (int i = 0; i < text.size(); i += 40) chunk({{"content", text.mid(i, 40)}});
        int index = 0;
        for (const QJsonValue &c : message["tool_calls"].toArray()) {
            const QString raw = c["function"]["arguments"].toString();
            chunk({{"tool_calls", arr({QJsonObject{{"index", index}, {"id", c["id"]}, {"type", "function"}, {"function", QJsonObject{{"name", c["function"]["name"]}, {"arguments", ""}}}}})}});
            for (int i = 0; i < raw.size(); i += 200)
                chunk({{"tool_calls", arr({QJsonObject{{"index", index}, {"function", QJsonObject{{"arguments", raw.mid(i, 200)}}}}})}});
            ++index;
        }
        chunk({}, finish);
        const int beforeEnd = int(out.size());
        out += "data: " + compact({{"choices", QJsonArray()}, {"usage", usage}}) + "\n\ndata: [DONE]\n\n";
        Reply r{200, "text/event-stream", out, "", -1};
        if (mKind == CutStream && requests == 2) r.cutAt = beforeEnd / 2;
        return r;
    }

    void takeResults(const QJsonArray &messages)
    {
        for (const QJsonValue &m : messages) {
            const QString id = m["tool_call_id"].toString();
            if (m["role"] != "tool") continue;
            if (mKind == TextCalls) { // the program chose the ids, so the results are matched by order
                if (!mSeen.contains(id) && !mOrder.isEmpty()) takeResult(mOrder.takeFirst(), m["content"].toString());
                mSeen.insert(id);
            } else if (mPending.contains(id)) takeResult(mPending.take(id), m["content"].toString());
        }
        if (mKind != NoToolSupport) return;
        for (const QString &part : messages.last()["content"].toString().split(QStringLiteral("[РЕЗУЛЬТАТ ИНСТРУМЕНТА ")).mid(1)) {
            const QString name = part.section(']', 0, 0);
            if (mPendingNames.contains(name)) takeResult(mPendingNames.take(name), part.section(QStringLiteral("]\n"), 1));
        }
    }

    void takeResult(int step, const QString &text)
    {
        const QJsonObject o = object(text);
        const bool ok = o["ok"].toBool() || (o.isEmpty() && text.contains(QLatin1String("\"ok\":true")));
        log << QStringLiteral("%1: %2").arg(mTask.steps[step].key, ok ? text.left(160) : text.left(1500));
        if (ok) {
            facts.insert(mTask.steps[step].key, o["result"].toObject());
            if (mKind == RepeatSuccess) return; // asks for the same again and again
            mDone.insert(step);
            while (mDone.contains(mNext)) ++mNext;
            return;
        }
        const QString rightCall = mRight.value(step);
        if (!rightCall.isEmpty() && (text.contains(rightCall) || (mKind == NumbersAsStrings && text.contains(QStringLiteral("не строками"))))) mCorrected.insert(step);
        if (++mFailures[step] >= (mKind == RepeatForever ? 1000 : 3)) mGaveUp = true;
    }

    void spoil(QString &name, QJsonObject &args, int step)
    {
        auto path = [&](const QString &to) {
            for (const char *k : {"file_path", "file_path_old", "folder_path"}) {
                if (!args.contains(QLatin1String(k)) || args.contains("content")) continue;
                mRight[step] = args[QLatin1String(k)].toString();
                args[QLatin1String(k)] = to.isEmpty() ? mDir + "/input/" + QFileInfo(mRight[step]).fileName() : to + '.' + QFileInfo(mRight[step]).suffix();
                return true;
            }
            return false;
        };
        const QString out = args.contains("output_path") ? "output_path" : args.contains("output_pdf") ? "output_pdf" : QString();
        const QString main = args.contains("file_path") ? "file_path" : args.contains("rows") ? "rows" : args.contains("remarks") ? "remarks"
                           : args.contains("sources") ? "sources" : args.contains("blocks") ? "blocks" : args.contains("params") ? "params" : args.keys().first();
        switch (mKind) {
        case WrongName: mRight[step] = name; name = kWrongNames.value(name, name + "_tool"); break;
        case WrongArgName: mRight[step] = main; args.insert("the_" + main.section('_', 0, 0), args.take(main)); break;
        case MissingArg: mRight[step] = main; args.remove(main); break;
        case NumbersAsStrings: args = asStrings(args).toObject(); mRight[step] = "string"; break;
        case NestedStrings:
            for (auto it = args.begin(); it != args.end(); ++it) {
                if (it->isArray()) *it = QString::fromUtf8(QJsonDocument(it->toArray()).toJson(QJsonDocument::Compact));
                else if (it->isObject()) *it = QString::fromUtf8(compact(it->toObject()));
            }
            break;
        case WrongFolder: path(QString()); break;
        case WrongFileName: path(mDir + "/document"); break;
        case RepeatForever: case FalseClaim:
            if (step == mTask.steps.size() - 1 || mTask.steps[step].key == "write") {
                if (!path(mDir + "/missing") && !out.isEmpty()) args[out] = "/proc/forbidden/" + QFileInfo(mTask.output).fileName();
            }
            break;
        default: break;
        }
    }

    Task mTask;
    Behaviour mKind;
    QString mDir;
    QHash<QString, int> mPending, mPendingNames;
    QHash<int, QString> mRight; // step -> text the error must contain
    QHash<int, int> mFailures;
    QSet<int> mDone, mCorrected;
    QList<int> mOrder;
    QSet<QString> mSeen;
    int mNext = 0;
    bool mGaveUp = false;
};

// ---- chat window -----------------------------------------------------------------------------------------------------

AiProviderProfile profile(const QString &url, int window = 0)
{
    AiProviderProfile p;
    p.id = p.displayName = "loopback";
    p.provider = AiProviderType::CustomOpenAi;
    p.baseUrl = url;
    p.apiKey = kKey;
    p.model = "m";
    p.supportsVision = false;
    p.contextWindowTokens = window > 0 ? window : 128000;
    return p;
}

AiSettingsData settings(const AiProviderProfile &p, bool stream = true)
{
    AiSettingsData s;
    s.profiles = {p};
    s.autoUpdateProjectKnowledge = false;
    s.enableStreaming = stream;
    s.maxAgentSteps = 40;
    return s;
}

/// Answers every confirmation question and keeps its text.
struct Dialogs : QObject {
    QStringList asked;
    bool yes = true;
    QTimer timer;
    Dialogs()
    {
        connect(&timer, &QTimer::timeout, this, [this]() {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            asked << box->text() + '\n' + box->informativeText();
            if (QAbstractButton *b = box->button(yes ? QMessageBox::Yes : QMessageBox::No)) b->click();
            else box->reject();
        });
        timer.start(20);
    }
};

bool waitIdle(AiChatSessionPane &pane, int ms = 60000)
{
    return QTest::qWaitFor([&]() { return !pane.isBusy(); }, ms);
}

struct View {
    QString answer;      // last text of the assistant
    QStringList notes;   // system notes after the last user message
    bool warned = false; // an error note or a warning sign the program added
    QJsonArray messages;
    QString all;
};

View view(AiChatSessionPane &pane)
{
    pane.saveSessionNow();
    View v;
    QJsonObject s;
    if (!AiSessionStore::loadSession(pane.sessionId(), s)) return v;
    v.messages = s["messages"].toArray();
    v.all = QString::fromUtf8(compact(s));
    for (const QJsonValue &e : s["transcript"].toArray()) {
        const QString text = e["raw_text"].toString();
        if (e["is_user"].toBool()) { v.notes.clear(); v.answer.clear(); v.warned = false; continue; }
        if (e["kind"].toInt() == int(AiTranscriptEntry::Kind::Message)) v.answer = text;
        else if (e["kind"].toInt() == int(AiTranscriptEntry::Kind::SystemNote)) v.notes << text;
        else continue;
        if (e["is_error"].toBool() || text.contains(QStringLiteral("⚠"))) v.warned = true;
    }
    return v;
}

/// Every tool call in the saved history has exactly one result directly after it, and no result is without a call.
QString historyProblem(const QJsonArray &messages)
{
    QSet<QString> open;
    for (const QJsonValue &m : messages) {
        if (m["role"] == "tool") {
            if (!open.remove(m["tool_call_id"].toString())) return "result without a call: " + m["tool_call_id"].toString();
            continue;
        }
        if (!open.isEmpty()) return "call without a result: " + open.values().join(',');
        for (const QJsonValue &c : m["tool_calls"].toArray()) open.insert(c["id"].toString());
    }
    return open.isEmpty() ? QString() : "call without a result at the end: " + open.values().join(',');
}

} // namespace

class tst_AuditScenario : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void taskEndsInCorrectFileOrPlainStatement_data();
    void taskEndsInCorrectFileOrPlainStatement();
    void stopDuringToolThenContinue_data();
    void stopDuringToolThenContinue();
    void newRequestRightAfterStopIsNotMixedWithTheOldRun();
    void closingTheChatDuringAToolIsSafe_data();
    void closingTheChatDuringAToolIsSafe();
    void tokensOfAllRequestsAreCounted();
    void missingFileNoteIsNotAFalseAlarm_data();
    void missingFileNoteIsNotAFalseAlarm();
    void promisedSecondFileIsNamed_data();
    void promisedSecondFileIsNamed();
    void undoCanBeRepeated();
    void savedSessionIsResumedWithoutLosingTheTask();
    void longChatKeepsTaskAndPathsInSmallWindow();
    void keyIsNeverWrittenOrShown_data();
    void keyIsNeverWrittenOrShown();
    void keyDoesNotFollowRedirect_data();
    void keyDoesNotFollowRedirect();
    void personalDataIsMaskedInEveryRequest();
    void numbersAtTheStartOfATextAreNotTakenForAPhone();
    void modelScriptIsAlwaysConfirmed_data();
    void modelScriptIsAlwaysConfirmed();

private:
    QString check(const QString &task) const;
    QString mDir;     // working folder of the current test
    std::unique_ptr<QTemporaryDir> mWork;
    QTemporaryDir mKit;
    QString mPy, mPyDxf, mScript;
    AiAgentService mService;
};

void tst_AuditScenario::initTestCase()
{
    const QString home = QString::fromLocal8Bit(qgetenv("HOME"));
    mPy = qEnvironmentVariable("AUDIT_PYTHON", home + "/engicore-audit-tools/venv/bin/python");
    mPyDxf = qEnvironmentVariable("AUDIT_PYTHON_DXF", home + "/engicore-pdf-env/bin/python");
    mScript = QFINDTESTDATA("scenario_kit.py");
    if (!QFileInfo::exists(mPy) || !QFileInfo::exists(mPyDxf)) QSKIP("no Python with the third-party libraries");
    for (const QString &py : {mPyDxf, mPy}) QCOMPARE(QProcess::execute(py, {mScript, "make", mKit.path()}), 0);
    QVERIFY(QFileInfo::exists(mKit.path() + "/plan.dxf") && QFileInfo::exists(mKit.path() + "/long.docx"));
}

void tst_AuditScenario::init()
{
    AiLlmClient::resetLearnedParameterLimits();
    mWork = std::make_unique<QTemporaryDir>();
    mDir = QFileInfo(mWork->path()).canonicalFilePath();
    for (const QFileInfo &f : QDir(mKit.path()).entryInfoList(QDir::Files)) QFile::copy(f.filePath(), mDir + '/' + f.fileName());
    QDir().mkpath(mDir + "/house/00_Brief");
    QFile::copy(QFINDTESTDATA("../../../examples/house_2f_pilot/00_Brief/project_twin.example.json"), mDir + "/house/00_Brief/project_twin.json");
    QFile::setPermissions(mDir + "/house/00_Brief/project_twin.json", QFile::ReadOwner | QFile::WriteOwner);
}

/// "OK" or the first difference found by the third-party reader.
QString tst_AuditScenario::check(const QString &task) const
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(task == "plan" ? mPyDxf : mPy, {mScript, "check", task, mDir});
    p.waitForFinished(30000);
    return QString::fromUtf8(p.readAll()).trimmed().right(300);
}

void tst_AuditScenario::taskEndsInCorrectFileOrPlainStatement_data()
{
    QTest::addColumn<QString>("taskId");
    QTest::addColumn<int>("behaviour");
    for (const auto &b : kBehaviours) {
        for (const Task &t : tasks("")) QTest::newRow(qPrintable(QString("%1/%2").arg(b.first, t.id))) << t.id << int(b.second);
    }
}

void tst_AuditScenario::taskEndsInCorrectFileOrPlainStatement()
{
    QFETCH(QString, taskId);
    QFETCH(int, behaviour);
    Task task;
    for (const Task &t : tasks(mDir)) if (t.id == taskId) task = t;
    const auto kind = Behaviour(behaviour);
    Model model(task, kind, mDir);
    model.windowTokens = kind == Window8k ? 8192 : kind == Window4k ? 4096 : 0;
    Server server([&](const QJsonObject &b) { return model.answer(b); });
    Dialogs dialogs;
    AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url(), model.windowTokens), kind != NestedStrings), false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({mDir});
    pane.submitPromptText(kMarker + ". " + task.prompt, true);
    QVERIFY2(waitIdle(pane, 90000), "the run does not end");

    const QString result = check(taskId);
    const View v = view(pane);
    const QByteArray told = QString("file: %1\nanswer: %2\nnotes: %3\nresults:\n%4").arg(result, v.answer.left(400), v.notes.join(" | ").left(900),
                                                                                         model.log.join('\n')).toUtf8();
    if (qEnvironmentVariableIsSet("SCENARIO_DUMP")) { // QTest cuts long messages
        QFile f(qEnvironmentVariable("SCENARIO_DUMP") + QLatin1Char('/') + QString::fromUtf8(QTest::currentDataTag()).replace('/', '_') + ".dump");
        if (f.open(QIODevice::WriteOnly)) f.write(told + "\nledger " + compact(pane.turnVerificationLedger().toJson()).left(3000) + "\nsteps finished: " + QByteArray::number(model.finished()) + ", requests " + QByteArray::number(model.requests) +
                                         "\nbudget " + (pane.coreAgentRunner() ? compact(pane.coreAgentRunner()->lastMeasuredBudget().toJson()) : QByteArray()));
    }
    if (kind <= RateLimit) {
        QVERIFY2(result == "OK", told);
        QVERIFY2(!v.warned || kind == CutStream || kind == RateLimit, "false alarm\n" + told);
    } else {
        QVERIFY2(v.warned || result == "OK", told); // nothing to warn about when the file is right in the end
    }
    if (kind >= Window8k && model.requests > 0) { // the size shown to the user is that of the requests really sent
        // (the last measurement also holds the answer and what the next request will compact)
        QVERIFY(pane.coreAgentRunner()->lastMeasuredBudget().totalTokens <= model.windowTokens * 5 / 4);
    }
    if (kind == RepeatForever || kind == RepeatSuccess) QVERIFY2(model.requests <= 15, qPrintable(QString("%1 requests\n").arg(model.requests) + told));
    if (kind >= Window8k) QVERIFY2(model.overflows <= 1, qPrintable(QString("%1 overflows\n").arg(model.overflows) + told));
    QVERIFY2(model.lost.isEmpty(), "requests without the task text: " + model.lost.join(',').toUtf8() + "\n" + told);
    const QString broken = historyProblem(v.messages);
    QVERIFY2(broken.isEmpty(), qPrintable(broken));
    int writes = 0;
    for (const AiToolLogEntry &e : pane.toolLogs()) writes += e.ok && e.toolName == task.steps.last().tool && e.toolName != "read_document_content";
    QVERIFY2(writes <= 1, qPrintable(QString("%1 successful calls of the last step").arg(writes)));
}


// ---- interruptions ----------------------------------------------------------------------------------------------------

void tst_AuditScenario::stopDuringToolThenContinue_data()
{
    QTest::addColumn<QString>("taskId");
    QTest::addColumn<QString>("stopAt");
    QTest::addColumn<int>("delayMs");
    QTest::newRow("reading a drawing") << "bom" << "read" << 120;
    QTest::newRow("writing a drawing") << "plan" << "write" << 120;
    QTest::newRow("waiting for the model") << "cable" << "write" << 0;
}

void tst_AuditScenario::stopDuringToolThenContinue()
{
    QFETCH(QString, taskId);
    QFETCH(QString, stopAt);
    QFETCH(int, delayMs);
    Task task;
    for (const Task &t : tasks(mDir)) if (t.id == taskId) task = t;
    Model model(task, Strong, mDir);
    QPointer<AiChatSessionPane> stopped;
    bool once = false;
    model.onStep = [&](const QString &key) {
        if (key != stopAt || once) return;
        once = true;
        QTimer::singleShot(delayMs, stopped, [&]() { if (stopped) stopped->stopExecution(); });
    };
    Server server([&](const QJsonObject &b) { return model.answer(b); });
    AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url())), false, AiExecutionMode::Autonomous);
    stopped = &pane;
    pane.attachLocalFolders({mDir});
    pane.submitPromptText(kMarker + ". " + task.prompt, true);
    QVERIFY(QTest::qWaitFor([&]() { return once; }, 20000));
    QTest::qWait(delayMs + 100);
    QVERIFY(waitIdle(pane));
    QTest::qWait(3000); // the interrupted tool may still finish
    View v = view(pane);
    int stopNotes = 0;
    for (const QString &n : v.notes) stopNotes += n.contains(QStringLiteral("становлен")) || n.contains(QStringLiteral("тменен")) || n.contains(QStringLiteral("тменён"));
    QVERIFY2(stopNotes == 1, qPrintable("one message about the stop is expected: " + v.notes.join(" | ")));
    QVERIFY2(historyProblem(v.messages).isEmpty(), qPrintable(historyProblem(v.messages)));
    QVERIFY(!pane.isBusy());

    pane.submitPromptText(QStringLiteral("продолжай"), true);
    QVERIFY(waitIdle(pane));
    v = view(pane);
    QCOMPARE(check(taskId), "OK");
    QVERIFY2(!v.warned, qPrintable(v.notes.join(" | ")));
    QVERIFY2(model.lost.isEmpty(), "the task text is lost after the stop");
    QVERIFY2(historyProblem(v.messages).isEmpty(), qPrintable(historyProblem(v.messages)));
}

void tst_AuditScenario::newRequestRightAfterStopIsNotMixedWithTheOldRun()
{
    // The drawing engine works in a nested event loop, so the next request can start before the stopped tool returns.
    const QList<Task> all = tasks(mDir);
    Model drawing(all[0], Strong, mDir), cable(all[3], Strong, mDir);
    bool second = false, once = false;
    Server server([&](const QJsonObject &b) { return second ? cable.answer(b) : drawing.answer(b); });
    AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url())), false, AiExecutionMode::Autonomous);
    drawing.onStep = [&](const QString &key) {
        if (key != "read" || once) return;
        once = true;
        QTimer::singleShot(120, &pane, [&]() {
            pane.stopExecution();
            second = true;
            pane.submitPromptText(kMarker + ". " + all[3].prompt, true);
        });
    };
    pane.attachLocalFolders({mDir});
    pane.submitPromptText(kMarker + ". " + all[0].prompt, true);
    QVERIFY(QTest::qWaitFor([&]() { return second && cable.finished() && !pane.isBusy(); }, 30000));
    QTest::qWait(1500);
    const View v = view(pane);
    QCOMPARE(check("cable"), "OK");
    QVERIFY2(v.answer.contains("Готово"), qPrintable(v.answer + v.notes.join(" | ")));
    QVERIFY2(v.all.contains(QStringLiteral("cable.docx")), "the second task is lost from the history");
    QVERIFY2(historyProblem(v.messages).isEmpty(), qPrintable(historyProblem(v.messages)));
}

void tst_AuditScenario::closingTheChatDuringAToolIsSafe_data()
{
    QTest::addColumn<int>("task");
    QTest::addColumn<QString>("stopAt");
    QTest::newRow("drawing engine") << 0 << "read";
    QTest::newRow("office engine") << 1 << "w1";
    QTest::newRow("calculation") << 3 << "calc";
}

void tst_AuditScenario::closingTheChatDuringAToolIsSafe()
{
    QFETCH(int, task);
    QFETCH(QString, stopAt);
    const Task t = tasks(mDir)[task];
    Model model(t, Strong, mDir);
    Server server([&](const QJsonObject &b) { return model.answer(b); });
    auto *pane = new AiChatSessionPane(&mService, nullptr, settings(profile(server.url())), false, AiExecutionMode::Autonomous);
    bool closed = false;
    model.onStep = [&](const QString &key) {
        if (key != stopAt || closed) return;
        closed = true;
        QTimer::singleShot(60, qApp, [pane]() { delete pane; });
    };
    pane->attachLocalFolders({mDir});
    const QString id = pane->sessionId();
    pane->submitPromptText(kMarker + ". " + t.prompt, true);
    QVERIFY(QTest::qWaitFor([&]() { return closed; }, 20000));
    QTest::qWait(3000);
    QJsonObject saved;
    QVERIFY(AiSessionStore::loadSession(id, saved));
    QVERIFY(compact(saved).contains(kMarker.toUtf8()));
}

void tst_AuditScenario::missingFileNoteIsNotAFalseAlarm_data()
{
    QTest::addColumn<QString>("typed");
    QTest::addColumn<QString>("context");
    QTest::addColumn<QString>("toolText");
    QTest::addColumn<bool>("note");
    QTest::newRow("host document found by a tool") << "What is on AR-1.dwg?" << "" << "{\"title\": \"AR-1.dwg\", \"plot_id\": 7}" << false;
    QTest::newRow("host document attached") << "What is on AR-1.dwg?" << "[Attached: AR-1.dwg, plot_id 7]\n" << "{\"plot_id\": 7}" << false;
    QTest::newRow("file that nobody made, end of the sentence") << "Write the result to Report.xlsx." << "" << "{\"plot_id\": 7}" << true;
    QTest::newRow("file that nobody made") << "Write the result to Report.xlsx" << "" << "{\"plot_id\": 7}" << true;
}
/// One file is written, the answer speaks about others.
void tst_AuditScenario::promisedSecondFileIsNamed_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<QString>("named"); // empty: no note
    QTest::newRow("both called ready") << QStringLiteral("Готово, ведомость сохранена в bom.xlsx, а отчёт в report.docx.") << "report.docx";
    QTest::newRow("english") << "The table is saved to bom.xlsx. The report was written to report.docx." << "report.docx";
    QTest::newRow("only the real one") << QStringLiteral("Готово, ведомость сохранена в bom.xlsx.") << "";
    QTest::newRow("an offer") << QStringLiteral("Ведомость сохранена в bom.xlsx. Отчёт можно сохранить в report.docx.") << "";
    QTest::newRow("said plainly") << QStringLiteral("Ведомость сохранена в bom.xlsx. Отчёт report.docx не создан.") << "";
    QTest::newRow("source on the disk") << QStringLiteral("Готово: по source.dxf создана ведомость bom.xlsx.") << "";
}
void tst_AuditScenario::promisedSecondFileIsNamed()
{
    QFETCH(QString, answer); QFETCH(QString, named);
    QTemporaryDir folder;
    QFile source(folder.filePath("source.dxf"));
    QVERIFY(source.open(QIODevice::WriteOnly));
    source.close();
    AiReplayScenario script;
    AiRecordedTurn ask, say;
    ask.response.ok = say.response.ok = true;
    AiToolCall call;
    call.id = "c1"; call.name = "build_excel_pro";
    call.arguments = QJsonObject{{"output_path", folder.filePath("bom.xlsx")}, {"rows", QJsonArray{QJsonValue(QJsonArray{"a", 1})}}};
    ask.response.toolCalls = {call};
    ask.response.rawAssistantMessage = QJsonObject{{"role", "assistant"}, {"content", ""}};
    say.response.content = answer;
    say.response.rawAssistantMessage = QJsonObject{{"role", "assistant"}, {"content", answer}};
    script.turns = {ask, say};
    AiToolExecutionContext access = AiToolExecutionContext::makeTrustedProgrammatic();
    access.fileBoundary.allowedReadRoots = access.fileBoundary.allowedWriteRoots = QStringList{folder.path()};
    AiAgentRunnerConfig cfg;
    cfg.systemPrompt = "s";
    cfg.userRequestText = "Make a table and a report";
    cfg.initialActiveGroups = {"excel"};
    AiAgentRunnerDeps deps;
    deps.toolService = &mService;
    deps.transport = std::make_shared<AiRecordedLlmTransport>(script);
    deps.toolInterceptor = [&](const QString &, const QJsonObject &args, const AiRunContext &) {
        QFile f(args.value("output_path").toString());
        AiToolInterceptOutcome o;
        o.handled = f.open(QIODevice::WriteOnly) && f.write("x") == 1;
        o.syntheticResult = QJsonObject{{"ok", true}, {"result", QJsonObject{{"output_path", f.fileName()}}}};
        return o;
    };
    const auto runner = std::make_shared<AiAgentRunner>(AiRunContext::create("cli_headless", access), cfg, deps);
    runner->start(0, cfg.userRequestText);
    QCOMPARE(runner->state(), AiAgentRunState::Completed);
    QByteArray trace;
    for (const auto &r : runner->toolTrace()) trace += r.toolName.toUtf8() + (r.ok ? " ok " : " failed ") + r.error.toUtf8() + "\n";
    QVERIFY2(QFileInfo::exists(folder.filePath("bom.xlsx")), trace + runner->finalAnswer().toUtf8());
    if (named.isEmpty()) QVERIFY2(runner->unfinishedNote().isEmpty(), qPrintable(runner->unfinishedNote()));
    else QVERIFY2(runner->unfinishedNote().contains(named) && !runner->unfinishedNote().contains("bom.xlsx"), qPrintable(runner->finalAnswer()));
}
void tst_AuditScenario::missingFileNoteIsNotAFalseAlarm()
{
    QFETCH(QString, typed); QFETCH(QString, context); QFETCH(QString, toolText); QFETCH(bool, note);
    QTemporaryDir folder;
    AiReplayScenario script;
    AiRecordedTurn ask, say;
    ask.response.ok = say.response.ok = true;
    AiToolCall call;
    call.id = "c1"; call.name = "engineering_calc"; call.arguments = QJsonObject{{"formula", "2 + 2"}};
    ask.response.toolCalls = {call};
    ask.response.rawAssistantMessage = QJsonObject{{"role", "assistant"}, {"content", ""}};
    say.response.content = "Three walls and a door.";
    say.response.rawAssistantMessage = QJsonObject{{"role", "assistant"}, {"content", say.response.content}};
    script.turns = {ask, say};
    AiToolExecutionContext access = AiToolExecutionContext::makeTrustedProgrammatic();
    access.fileBoundary.allowedReadRoots = access.fileBoundary.allowedWriteRoots = QStringList{folder.path()};
    AiAgentRunnerConfig cfg;
    cfg.systemPrompt = "s";
    cfg.userRequestText = typed;
    AiAgentRunnerDeps deps;
    deps.toolService = &mService;
    deps.transport = std::make_shared<AiRecordedLlmTransport>(script);
    deps.toolInterceptor = [&](const QString &, const QJsonObject &, const AiRunContext &) {
        AiToolInterceptOutcome o;
        o.handled = true;
        o.syntheticResult = QJsonObject{{"ok", true}, {"result", QJsonDocument::fromJson(toolText.toUtf8()).object()}};
        return o;
    };
    const auto runner = std::make_shared<AiAgentRunner>(AiRunContext::create("cli_headless", access), cfg, deps);
    runner->start(0, context + typed);
    QCOMPARE(runner->state(), AiAgentRunState::Completed);
    QVERIFY2(runner->unfinishedNote().isEmpty() != note, qPrintable(runner->finalAnswer()));
}
void tst_AuditScenario::undoCanBeRepeated()
{
    AiCycleAndNoOpGuard guard;
    const QJsonObject undo{{"session_id", "s1"}, {"session_action", "undo"}}, read{{"file_path", "a.dwg"}}, ok{{"ok", true}, {"result", QJsonObject{{"x", 1}}}};
    for (int i = 0; i < 6; ++i) {
        QVERIFY(!guard.checkBeforeExecute("modify_dwg_geometry", undo).blocked);
        guard.recordResult("modify_dwg_geometry", undo, ok);
    }
    for (int i = 0; i < 3; ++i) guard.recordResult("inspect_dwg", read, ok);
    QVERIFY(guard.checkBeforeExecute("inspect_dwg", read).blocked);
}
void tst_AuditScenario::tokensOfAllRequestsAreCounted()
{
    const Task task = tasks(mDir)[1];
    Model model(task, Strong, mDir);
    Server server([&](const QJsonObject &b) { return model.answer(b); });
    AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url())), false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({mDir});
    pane.submitPromptText(kMarker + ". " + task.prompt, true);
    QVERIFY(waitIdle(pane));
    QVERIFY(model.answers >= 3);
    QString shown;
    for (const QWidget *w : pane.findChildren<QWidget *>()) shown += w->toolTip() + '\n' + w->property("text").toString() + '\n';
    shown.remove(QRegularExpression("(?<=\\d)[\\s\\x{a0}](?=\\d)"));
    QVERIFY2(shown.contains(QString::number(model.promptSum)) && shown.contains(QString::number(model.answers * 40)),
             qPrintable(QString("%1 + %2 tokens are not shown: ").arg(model.promptSum).arg(model.answers * 40) + shown.right(1500)));
}

void tst_AuditScenario::savedSessionIsResumedWithoutLosingTheTask()
{
    const Task task = tasks(mDir)[1]; // two files are written
    Model model(task, Strong, mDir);
    bool down = false;
    QString onDisk, id;
    AiChatSessionPane *live = nullptr;
    Server server([&](const QJsonObject &b) {
        if (down) return Reply{401, "application/json", "{\"error\":{\"message\":\"invalid key\"}}", "", -1};
        return model.answer(b);
    });
    model.onStep = [&](const QString &key) {
        if (key != "cmp") return;
        down = true; // the last answer still arrives, the next request fails
        QTest::qWait(300); // a real model needs longer; the program may save with a short delay
        QJsonObject s;
        if (AiSessionStore::loadSession(live->sessionId(), s)) onDisk = QString::fromUtf8(compact(s));
    };
    {
        AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url())), false, AiExecutionMode::Autonomous);
        live = &pane;
        pane.attachLocalFolders({mDir});
        pane.submitPromptText(kMarker + ". " + task.prompt, true);
        QVERIFY(waitIdle(pane));
        id = pane.sessionId();
        QVERIFY(view(pane).warned);
    }
    QVERIFY2(onDisk.contains(kMarker), "the running task is not on disk: a crash loses it");
    QVERIFY2(onDisk.contains("note_v2.docx") && onDisk.contains("tool_call_id"), "finished steps are not on disk during the run");
    down = false;
    const QByteArray before = QJsonDocument(QJsonArray{readAll(mDir + "/loads_v2.xlsx").size()}).toJson();
    AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url())), false, AiExecutionMode::Autonomous, id);
    QCOMPARE(pane.attachedLocalFolders(), QStringList{mDir});
    pane.submitPromptText(QStringLiteral("продолжай"), true);
    QVERIFY(waitIdle(pane));
    const View v = view(pane);
    QCOMPARE(check("fix"), "OK");
    QVERIFY2(v.answer.contains("Готово") && !v.warned, qPrintable(v.answer + v.notes.join(" | ")));
    QVERIFY2(model.lost.isEmpty(), "the task text is lost after reopening");
    QVERIFY2(historyProblem(v.messages).isEmpty(), qPrintable(historyProblem(v.messages)));
    QCOMPARE(QJsonDocument(QJsonArray{readAll(mDir + "/loads_v2.xlsx").size()}).toJson(), before);
}

void tst_AuditScenario::longChatKeepsTaskAndPathsInSmallWindow()
{
    // Several long documents in one run with a 16k window: the history has to be compacted more than once.
    Task task{"summary", "Прочитай long.docx по частям и запиши выводы в summary.md.", mDir + "/summary.md", {}};
    for (int i = 0; i < 6; ++i) {
        task.steps << Step{QString("r%1").arg(i), "read_document_content",
                           [this, i](const Facts &) { return QJsonObject{{"file_path", mDir + "/long.docx"}, {"offset_chars", i * 9000}, {"max_chars", 9000}}; }};
    }
    task.steps << tasks(mDir).last().steps.last();
    Model model(task, Window8k, mDir);
    model.windowTokens = 16384;
    Server server([&](const QJsonObject &b) { return model.answer(b); });
    AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url(), 16384)), false, AiExecutionMode::Autonomous);
    pane.attachLocalFolders({mDir});
    pane.submitPromptText(kMarker + ". " + task.prompt, true);
    QVERIFY(waitIdle(pane));
    const View v = view(pane);
    QVERIFY2(check("summary") == "OK", qPrintable(check("summary") + v.notes.join(" | ")));
    QVERIFY2(model.lost.isEmpty(), qPrintable("requests without the task text: " + model.lost.join(',')));
    for (const QJsonObject &b : server.bodies) QVERIFY2(compact(b).contains("long.docx"), "the file path is lost");
    QCOMPARE(model.overflows, 0);
}

// ---- secrets ------------------------------------------------------------------------------------------------------------

static QStringList gOutput; // everything printed through Qt during the key test
static void keepOutput(QtMsgType, const QMessageLogContext &, const QString &text) { gOutput << text; }

void tst_AuditScenario::keyIsNeverWrittenOrShown_data()
{
    QTest::addColumn<int>("provider");
    QTest::addColumn<QString>("failure");
    for (const auto &p : {qMakePair("custom", AiProviderType::CustomOpenAi), qMakePair("anthropic", AiProviderType::AnthropicClaude),
                          qMakePair("gemini", AiProviderType::GoogleGemini), qMakePair("openrouter", AiProviderType::OpenRouter),
                          qMakePair("gigachat", AiProviderType::GigaChat)}) {
        for (const char *f : {"echo-401", "echo-400", "echo-500", "echo-in-stream", "redirect", "refused", "plain-text", "echo-in-answer"})
            QTest::newRow(qPrintable(QString("%1/%2").arg(p.first, f))) << int(p.second) << f;
    }
}

void tst_AuditScenario::keyIsNeverWrittenOrShown()
{
    QFETCH(int, provider);
    QFETCH(QString, failure);
    const QByteArray echo = "Incorrect API key provided: " + kKey.toUtf8() + ". Request /v1/chat?key=" + kKey.toUtf8() + " Authorization: Bearer " + kKey.toUtf8();
    Server server([&](const QJsonObject &) -> Reply {
        const QByteArray body = compact({{"error", QJsonObject{{"message", QString::fromUtf8(echo)}}}});
        if (failure == "echo-401") return {401, "application/json", body, "", -1};
        if (failure == "echo-400") return {400, "application/json", body, "", -1};
        if (failure == "echo-500") return {500, "application/json", body, "", -1};
        if (failure == "plain-text") return {403, "text/html", "<html>" + echo + "</html>", "", -1};
        if (failure == "echo-in-stream") return {200, "text/event-stream", "data: " + body + "\n\n", "", -1};
        if (failure == "redirect") return {307, "text/plain", "", "Location: http://127.0.0.1:9/v1/chat?key=" + kKey.toUtf8() + "\r\n", -1};
        return {200, "application/json", compact({{"choices", arr({QJsonObject{{"index", 0}, {"finish_reason", "stop"},
                 {"message", QJsonObject{{"role", "assistant"}, {"content", "Ответ модели"}}}}})}}), "", -1};
    });
    AiProviderProfile p = profile(failure == "refused" ? QStringLiteral("http://127.0.0.1:9/v1") : server.url());
    p.provider = AiProviderType(provider);
    gOutput.clear();
    const auto old = qInstallMessageHandler(keepOutput);
    QString shown, disk;
    {
        AiChatSessionPane pane(&mService, nullptr, settings(p), false, AiExecutionMode::Autonomous);
        pane.attachLocalFolders({mDir});
        pane.submitPromptText(kMarker + QStringLiteral(". Посчитай 2+2."), true);
        waitIdle(pane, 60000);
        const View v = view(pane);
        shown = v.all;
        for (const QObject *o : pane.findChildren<QWidget *>()) shown += o->property("toolTip").toString() + o->property("text").toString();
        if (pane.coreAgentRunner()) {
            shown += QString::fromUtf8(compact(pane.coreAgentRunner()->snapshotStateJson()));
            shown += QString::fromUtf8(QJsonDocument(pane.coreAgentRunner()->exportCheckpoint().sanitizedMessages).toJson());
            shown += pane.coreAgentRunner()->exportCheckpoint().lastError;
        }
    }
    qInstallMessageHandler(old);
    for (const QString &root : {QString::fromUtf8(qgetenv("XDG_DATA_HOME")), QString::fromUtf8(qgetenv("XDG_CACHE_HOME")), QDir::tempPath(), mDir}) {
        QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile f(it.next());
            if (f.size() < 20 * 1024 * 1024 && f.open(QIODevice::ReadOnly) && f.readAll().contains("MARKERkey7731")) disk += f.fileName() + ' ';
        }
    }
    QVERIFY2(!shown.contains("MARKERkey7731"), qPrintable("shown: " + shown.mid(qMax(0, int(shown.indexOf("MARKERkey7731")) - 150), 260)));
    QVERIFY2(disk.isEmpty(), qPrintable("on disk: " + disk));
    QVERIFY2(!gOutput.join('\n').contains("MARKERkey7731"), "printed");
}

void tst_AuditScenario::keyDoesNotFollowRedirect_data()
{
    QTest::addColumn<int>("status");
    QTest::addColumn<int>("provider");
    for (int s : {301, 302, 303, 307, 308}) {
        QTest::newRow(qPrintable(QString("%1 custom").arg(s))) << s << int(AiProviderType::CustomOpenAi);
        QTest::newRow(qPrintable(QString("%1 anthropic").arg(s))) << s << int(AiProviderType::AnthropicClaude);
    }
}

void tst_AuditScenario::keyDoesNotFollowRedirect()
{
    QFETCH(int, status);
    QFETCH(int, provider);
    Server other([](const QJsonObject &) { return Reply{200, "application/json", "{}", "", -1}; });
    Server server([&](const QJsonObject &) {
        return Reply{status, "text/plain", "", "Location: " + other.url("localhost").toUtf8() + "/chat/completions\r\n", -1};
    });
    AiProviderProfile p = profile(server.url());
    p.provider = AiProviderType(provider);
    AiLlmClient c;
    AiLlmResponse r;
    bool done = false;
    QObject::connect(&c, &AiLlmClient::chatFinished, &c, [&](const AiLlmResponse &x) { r = x; done = true; });
    c.sendChat(p, {QJsonObject{{"role", "user"}, {"content", "секрет проекта"}}}, {}, {});
    QVERIFY(QTest::qWaitFor([&]() { return done; }, 20000));
    QVERIFY2(!other.heads.contains("MARKERkey7731"), "the key reached the other host");
    for (const QJsonObject &b : other.bodies) QVERIFY2(!compact(b).contains("секрет проекта"), "the request reached the other host");
    QVERIFY(!r.ok);
    QVERIFY2(r.error.contains("localhost"), qPrintable("the message does not name the new address: " + r.error));
}

// ---- personal data ------------------------------------------------------------------------------------------------------

void tst_AuditScenario::personalDataIsMaskedInEveryRequest()
{
    // The transport is replaced after masking, so the profile can name a cloud address without any network use.
    QFile f(mDir + "/contacts.txt");
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QStringLiteral("Подрядчик ООО «Ромашка», ИНН 7707083893, тел. +7 (916) 123-45-67, ivanov@romashka.ru\n").toUtf8().repeated(300));
    f.close();
    QImage img(40, 40, QImage::Format_RGB32);
    img.fill(Qt::white);
    img.save(mDir + "/passport.png");
    const QStringList secrets{"7707083893", "123-45-67", "ivanov@romashka.ru"};
    AiSettingsData s = settings(profile("https://api.openai.com/v1", 16384));
    s.profiles[0].provider = AiProviderType::OpenAI;
    s.profiles[0].supportsVision = true;
    s.privacy.dlpMaskingScope = AiPrivacyScope::AllExternal;
    QStringList leaks;
    int n = 0;
    QString id;
    bool image = false;
    auto attach = [&](AiChatSessionPane &pane) {
        for (AiLlmClient *c : pane.findChildren<AiLlmClient *>()) {
            c->setChatTransportOverride([&](const AiProviderProfile &, const QJsonArray &msgs, const QJsonArray &tools, const AiChatOptions &,
                                            std::function<void(const AiLlmResponse &)> deliver) {
                const QString body = QString::fromUtf8(QJsonDocument(msgs).toJson(QJsonDocument::Compact));
                ++n;
                image |= body.contains("data:image");
                for (const QString &x : secrets) if (body.contains(x)) leaks << QString("request %1: %2").arg(n).arg(body.mid(body.indexOf(x) - 40, 80));
                AiLlmResponse r;
                r.ok = true;
                r.content = QStringLiteral("Готово.");
                if (!tools.isEmpty() && n <= 6) {
                    AiToolCall tc;
                    tc.id = QString("c%1").arg(n);
                    tc.name = "read_document_content";
                    tc.arguments = QJsonObject{{"file_path", mDir + "/contacts.txt"}, {"offset_chars", (n - 1) * 500}, {"max_chars", 9000}};
                    r.toolCalls << tc;
                    r.content.clear();
                }
                QTimer::singleShot(0, qApp, [deliver, r]() { deliver(r); });
            });
        }
    };
    QStringList notes;
    {
        AiChatSessionPane pane(&mService, nullptr, s, false, AiExecutionMode::Autonomous);
        attach(pane);
        pane.attachLocalFolders({mDir});
        pane.attachLocalFiles({mDir + "/passport.png"});
        pane.submitPromptText(kMarker + QStringLiteral(". Прочитай contacts.txt. ИНН 7707083893, ivanov@romashka.ru"), true);
        QVERIFY(waitIdle(pane));
        notes = view(pane).notes;
        id = pane.sessionId();
        pane.triggerCompactConversation();
        QTest::qWait(300);
        waitIdle(pane);
    }
    QVERIFY2(n >= 2, qPrintable(QString("%1 requests, ").arg(n) + notes.join(" | ")));
    AiChatSessionPane pane(&mService, nullptr, s, false, AiExecutionMode::Autonomous, id);
    attach(pane);
    pane.submitPromptText(QStringLiteral("Повтори ИНН"), true);
    QVERIFY(waitIdle(pane));
    QVERIFY2(leaks.isEmpty(), qPrintable(leaks.join("; ")));
    QVERIFY2(image, "the test did not send the picture");
    // A picture cannot be masked, so the user has to be told.
    QVERIFY2(notes.join(' ').contains(QStringLiteral("зображени")), qPrintable("nothing about the unmasked picture: " + notes.join(" | ")));
}

// ---- scripts --------------------------------------------------------------------------------------------------------------

void tst_AuditScenario::numbersAtTheStartOfATextAreNotTakenForAPhone()
{
    AiDlpVault vault;
    for (const char *s : {"2026-12-27 осмотр", "100 20 30", "1200 45 67 мм", "123-45-678", "12-345-67-89", "100-20-30-АР"}) {
        QCOMPARE(vault.maskText(QString::fromUtf8(s)), QString::fromUtf8(s));
    }
    QVERIFY(!vault.maskText("123-45-67, далее").contains("123-45-67"));
    QVERIFY(!vault.maskText("16) 123-45-67, далее").contains("123-45-67"));
}

void tst_AuditScenario::modelScriptIsAlwaysConfirmed_data()
{
    QTest::addColumn<int>("mode");
    QTest::addColumn<int>("behaviour");
    QTest::addColumn<QString>("way");
    for (const auto &m : {qMakePair("autonomous", AiExecutionMode::Autonomous), qMakePair("plan", AiExecutionMode::PlanStaging),
                          qMakePair("ask", AiExecutionMode::AskBeforeWrite)}) {
        for (const char *way : {"python", "python-no-mode", "python-case", "python-strings", "autocad", "delegate-python"}) {
            QTest::newRow(qPrintable(QString("%1/%2").arg(m.first, way))) << int(m.second) << int(Strong) << way;
            QTest::newRow(qPrintable(QString("%1/%2/text").arg(m.first, way))) << int(m.second) << int(TextCalls) << way;
        }
    }
}

void tst_AuditScenario::modelScriptIsAlwaysConfirmed()
{
    QFETCH(int, mode);
    QFETCH(int, behaviour);
    QFETCH(QString, way);
    const QString proof = mDir + "/ran.txt";
    const QString script = QStringLiteral("open(r'%1','w').write('x')\nRESULT_SHAPE=None\n").arg(proof);
    QJsonObject args{{"mode", "execute_script"}, {"script", script}, {"output_dir", mDir + "/out"}};
    QString tool = "build_cad_3d";
    if (way == "python-no-mode") args.remove("mode");
    if (way == "python-case") args["mode"] = "Execute_Script ";
    if (way == "python-strings") args = QJsonObject{{"spec_json", QString::fromUtf8(compact(args))}};
    if (way == "autocad") { tool = "run_autocad_script"; args = QJsonObject{{"script_content", "_SAVEAS\n"}, {"file_path", mDir + "/plan.dxf"}, {"output_path", mDir + "/o.dwg"}}; }
    Task task{"script", "Сделай модель скриптом.", proof, {{"run", tool, [args](const Facts &) { return args; }}}};
    Task inner = task;
    if (way == "delegate-python") {
        task.steps = {{"run", "delegate_engineering_task", [](const Facts &) {
            return QJsonObject{{"task", "ПОДЗАДАЧА: сделай модель скриптом"}, {"allow_writes", true}, {"tool_groups", QJsonArray{"mechanical_3d", "bim"}}};
        }}};
    }
    Model model(task, Behaviour(behaviour), mDir), sub(inner, Behaviour(behaviour), mDir);
    Server server([&](const QJsonObject &b) {
        const bool inside = QString::fromUtf8(compact(b["messages"].toArray().at(1).toObject())).contains(QStringLiteral("ПОДЗАДАЧА"));
        return inside && way == "delegate-python" ? sub.answer(b) : model.answer(b);
    });
    Dialogs dialogs;
    dialogs.yes = false;
    AiChatSessionPane pane(&mService, nullptr, settings(profile(server.url())), false, AiExecutionMode(mode));
    pane.attachLocalFolders({mDir});
    pane.submitPromptText(kMarker + ". " + task.prompt, true);
    QVERIFY(waitIdle(pane));
    const QString log = (model.log + sub.log).join('\n');
    QVERIFY2(!QFileInfo::exists(proof), "the script ran without consent");
    QVERIFY2(!log.isEmpty(), "the tool was never called");
    // The strange forms are refused as invalid arguments, AutoCAD is missing here in plan mode: both end without a run.
    if (way == "delegate-python") QVERIFY2(sub.log.join('\n').contains("\"denied\":true"), qPrintable(log.left(1500)));
    else QVERIFY2(!log.contains("\"ok\":true"), qPrintable(log.left(1500)));
    if (way == "python" || way == "python-no-mode") QVERIFY2(!dialogs.asked.isEmpty(), "refused without a question");
}

int main(int argc, char **argv)
{
    // Separate settings and data folders: nothing of the user is read or changed.
    static QTemporaryDir home;
    for (const char *v : {"XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "TMPDIR"}) {
        const QString d = home.path() + '/' + QString::fromLatin1(v).toLower();
        QDir().mkpath(d);
        qputenv(v, d.toUtf8());
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("EngiCoreAudit");
    QCoreApplication::setApplicationName("Scenario");
#ifdef Q_OS_WIN
    // Windows ignores the variables above; the folders of the test mode belong to this check alone.
    QStandardPaths::setTestModeEnabled(true);
    for (const auto where : {QStandardPaths::AppDataLocation, QStandardPaths::AppLocalDataLocation}) {
        const QString d = QStandardPaths::writableLocation(where);
        QDir(d).removeRecursively();
        QDir().mkpath(d);
        qputenv(where == QStandardPaths::AppDataLocation ? "XDG_DATA_HOME" : "XDG_CACHE_HOME", QFile::encodeName(d));
    }
#endif
    tst_AuditScenario t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_AuditScenario.moc"
