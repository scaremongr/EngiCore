#include "AiMessageDialect.h"
#include "AiCliSubscriptionBackend.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace {

QString roleOf(const QJsonObject &m) { return m.value(QLatin1String("role")).toString(); }

QString compactJson(const QJsonObject &o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

bool isImagePart(const QJsonObject &part)
{
    const QString type = part.value(QLatin1String("type")).toString();
    return type == QLatin1String("image_url") || type == QLatin1String("input_image") || type == QLatin1String("image");
}

QJsonArray contentParts(const QJsonValue &content)
{
    if (content.isArray()) return content.toArray();
    const QString text = content.toString();
    return text.isEmpty() ? QJsonArray() : QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}};
}

QJsonValue joinedContent(const QJsonValue &a, const QJsonValue &b)
{
    if (!a.isArray() && !b.isArray()) {
        const QString first = a.toString();
        const QString second = b.toString();
        return first.isEmpty() ? second : second.isEmpty() ? first : first + QStringLiteral("\n\n") + second;
    }
    QJsonArray parts = contentParts(a);
    for (const QJsonValue &p : contentParts(b)) parts.append(p);
    return parts;
}

QJsonObject argumentsObject(const QJsonValue &v)
{
    return v.isObject() ? v.toObject() : QJsonDocument::fromJson(v.toString().toUtf8()).object();
}

QString resultForName(const QHash<QString, QString> &names, const QJsonObject &toolMessage)
{
    const QString own = toolMessage.value(QLatin1String("name")).toString();
    return own.isEmpty() ? names.value(toolMessage.value(QLatin1String("tool_call_id")).toString(), QStringLiteral("tool")) : own;
}

} // namespace

QString AiMessageDialect::contentText(const QJsonValue &content, QString *thinkingOut)
{
    if (!content.isArray()) return content.toString();
    QString text;
    for (const QJsonValue &v : content.toArray()) {
        if (v.isString()) {
            text += v.toString();
            continue;
        }
        const QJsonObject part = v.toObject();
        if (part.value(QLatin1String("type")).toString() == QLatin1String("thinking")) {
            if (thinkingOut) *thinkingOut += contentText(part.value(QLatin1String("thinking")));
        } else {
            text += part.value(QLatin1String("text")).toString();
        }
    }
    return text;
}

QJsonArray AiMessageDialect::singleSystem(const QJsonArray &messages)
{
    int count = 0;
    for (const QJsonValue &v : messages) count += roleOf(v.toObject()) == QLatin1String("system");
    if (count == 0 || (count == 1 && roleOf(messages.first().toObject()) == QLatin1String("system"))) return messages;
    QJsonObject system{{"role", "system"}};
    QJsonArray rest;
    for (const QJsonValue &v : messages) {
        const QJsonObject m = v.toObject();
        if (roleOf(m) == QLatin1String("system")) system.insert("content", joinedContent(system.value("content"), m.value("content")));
        else rest.append(m);
    }
    rest.prepend(system);
    return rest;
}

bool AiMessageDialect::hasImages(const QJsonArray &messages)
{
    for (const QJsonValue &v : messages) {
        for (const QJsonValue &p : v.toObject().value(QLatin1String("content")).toArray()) {
            if (isImagePart(p.toObject())) return true;
        }
    }
    return false;
}

QJsonArray AiMessageDialect::withoutImages(const QJsonArray &messages, bool *changedOut)
{
    QJsonArray out;
    for (const QJsonValue &v : messages) {
        QJsonObject m = v.toObject();
        int images = 0;
        QStringList texts;
        for (const QJsonValue &p : m.value("content").toArray()) {
            if (isImagePart(p.toObject())) ++images;
            else if (!p.toObject().value("text").toString().isEmpty()) texts.append(p.toObject().value("text").toString());
        }
        if (images > 0) {
            texts.append(QStringLiteral("[Изображений: %1. Они не переданы: модель принимает только текст. "
                                        "Не описывай их, используй текст документа или OCR.]").arg(images));
            m.insert("content", texts.join(QStringLiteral("\n")));
            if (changedOut) *changedOut = true;
        }
        out.append(m);
    }
    return out;
}

QJsonArray AiMessageDialect::systemInUser(const QJsonArray &messages)
{
    QJsonArray out = singleSystem(messages);
    if (out.isEmpty() || roleOf(out.first().toObject()) != QLatin1String("system")) return messages;
    const QJsonValue system = out.takeAt(0).toObject().value("content");
    if (!out.isEmpty() && roleOf(out.first().toObject()) == QLatin1String("user")) {
        QJsonObject user = out.first().toObject();
        user.insert("content", joinedContent(system, user.value("content")));
        out[0] = user;
    } else {
        out.prepend(QJsonObject{{"role", "user"}, {"content", system}});
    }
    return out;
}

QJsonArray AiMessageDialect::alternatingRoles(const QJsonArray &messages)
{
    QJsonArray out;
    for (const QJsonValue &v : messages) {
        const QJsonObject m = v.toObject();
        const QString role = roleOf(m);
        if (role == QLatin1String("assistant") && (out.isEmpty() || roleOf(out.last().toObject()) == QLatin1String("system"))) {
            out.append(QJsonObject{{"role", "user"}, {"content", QStringLiteral("Продолжай работу.")}});
        }
        QJsonObject last = out.isEmpty() ? QJsonObject() : out.last().toObject();
        const bool joinable = (role == QLatin1String("user") || role == QLatin1String("assistant")) && roleOf(last) == role &&
                              !last.contains("tool_calls") && !m.contains("tool_calls");
        if (joinable) {
            last.insert("content", joinedContent(last.value("content"), m.value("content")));
            out[out.size() - 1] = last;
        } else {
            out.append(m);
        }
    }
    return out;
}

QJsonArray AiMessageDialect::acceptableCallIds(const QJsonArray &messages, bool mistral)
{
    static const QRegularExpression claudeRe(QStringLiteral("^[a-zA-Z0-9_-]{1,64}$"));
    static const QRegularExpression mistralRe(QStringLiteral("^[a-zA-Z0-9]{9}$"));
    auto accepted = [mistral](const QString &id) {
        if ((mistral ? mistralRe : claudeRe).match(id).hasMatch()) return id;
        const QString hash = QString::fromLatin1(QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex());
        return mistral ? hash.left(9) : QStringLiteral("call_") + hash.left(20);
    };
    QJsonArray out;
    for (const QJsonValue &v : messages) {
        QJsonObject m = v.toObject();
        QJsonArray calls = m.value("tool_calls").toArray();
        for (int i = 0; i < calls.size(); ++i) {
            QJsonObject call = calls.at(i).toObject();
            call.insert("id", accepted(call.value("id").toString()));
            calls[i] = call;
        }
        if (!calls.isEmpty()) m.insert("tool_calls", calls);
        if (m.contains("tool_call_id")) m.insert("tool_call_id", accepted(m.value("tool_call_id").toString()));
        out.append(m);
    }
    return out;
}

QJsonArray AiMessageDialect::toGigaChat(const QJsonArray &messages)
{
    QJsonArray out;
    QHash<QString, QString> names;
    auto resultMessage = [](const QString &name, const QString &text) {
        // The API accepts only a JSON object written as a string.
        const bool isObject = QJsonDocument::fromJson(text.toUtf8()).isObject();
        return QJsonObject{{"role", "function"}, {"name", name},
                           {"content", isObject ? text : compactJson(QJsonObject{{"result", text}})}};
    };
    for (int i = 0; i < messages.size(); ++i) {
        const QJsonObject m = messages.at(i).toObject();
        const QString role = roleOf(m);
        const QString text = contentText(m.value("content"));
        if (role == QLatin1String("tool")) {
            out.append(resultMessage(resultForName(names, m), text));
            continue;
        }
        const QJsonArray calls = m.value("tool_calls").toArray();
        if (calls.isEmpty()) {
            out.append(QJsonObject{{"role", role}, {"content", text}});
            continue;
        }
        QHash<QString, QString> results;
        int next = i + 1;
        for (; next < messages.size() && roleOf(messages.at(next).toObject()) == QLatin1String("tool"); ++next) {
            const QJsonObject r = messages.at(next).toObject();
            results.insert(r.value("tool_call_id").toString(), contentText(r.value("content")));
        }
        // One message holds one call, so parallel calls of another model become consecutive steps.
        for (int k = 0; k < calls.size(); ++k) {
            const QJsonObject call = calls.at(k).toObject();
            const QJsonObject fn = call.value("function").toObject();
            const QString id = call.value("id").toString();
            const QString name = fn.value("name").toString();
            QJsonObject assistant{{"role", "assistant"}, {"content", k == 0 ? text : QString()},
                                  {"function_call", QJsonObject{{"name", name}, {"arguments", argumentsObject(fn.value("arguments"))}}}};
            const QString state = m.value("functions_state_id").toString();
            if (!state.isEmpty()) assistant.insert("functions_state_id", state);
            out.append(assistant);
            out.append(resultMessage(name, results.value(id, QStringLiteral("{\"ok\":false,\"error\":\"no result\"}"))));
        }
        i = next - 1;
    }
    return out;
}

void AiMessageDialect::toTextTools(QJsonObject &body)
{
    const QJsonArray tools = body.value("tools").toArray();
    for (const char *key : {"tools", "tool_choice", "parallel_tool_calls"}) body.remove(QLatin1String(key));
    QJsonArray messages;
    if (!tools.isEmpty()) {
        messages.append(QJsonObject{{"role", "system"}, {"content", QString()}});
    }
    QHash<QString, QString> names;
    for (const QJsonValue &v : body.value("messages").toArray()) {
        QJsonObject m = v.toObject();
        if (roleOf(m) == QLatin1String("tool")) {
            const QString name = resultForName(names, m);
            messages.append(QJsonObject{{"role", "user"}, {"content", QStringLiteral("[РЕЗУЛЬТАТ ИНСТРУМЕНТА %1]\n%2")
                                                                          .arg(name, contentText(m.value("content")))}});
            continue;
        }
        QStringList lines;
        const QString text = contentText(m.value("content"));
        if (!text.isEmpty()) lines.append(text);
        for (const QJsonValue &c : m.value("tool_calls").toArray()) {
            const QJsonObject fn = c.toObject().value("function").toObject();
            const QString name = fn.value("name").toString();
            names.insert(c.toObject().value("id").toString(), name);
            lines.append(QStringLiteral("<tool_call>%1</tool_call>")
                             .arg(compactJson(QJsonObject{{"name", name}, {"arguments", argumentsObject(fn.value("arguments"))}})));
        }
        if (m.contains("tool_calls")) {
            m.remove("tool_calls");
            m.insert("content", lines.join(QLatin1Char('\n')));
        }
        messages.append(m);
    }
    messages = singleSystem(messages);
    if (!tools.isEmpty()) {
        // After the instructions: a small model follows the end of a long prompt best.
        QJsonObject system = messages.first().toObject();
        system.insert("content", joinedContent(system.value("content"), AiCliSubscriptionBackend::textToolProtocol(tools)));
        messages[0] = system;
    }
    body.insert("messages", alternatingRoles(messages));
}

QList<AiToolCall> AiMessageDialect::textToolCalls(const QString &source, const QJsonArray &offeredTools,
                                                  QString *cleanTextOut, QString *unofferedNameOut)
{
    if (cleanTextOut) *cleanTextOut = source;
    if (offeredTools.isEmpty() || source.trimmed().isEmpty()) return {};
    QSet<QString> offered;
    for (const QJsonValue &v : offeredTools) offered.insert(v.toObject().value("function").toObject().value("name").toString());

    QList<AiToolCall> calls;
    QString unoffered;
    // `payload` is the JSON of one call; broken JSON gives a failed call, for which the runner asks a correction.
    auto take = [&](const QString &payload) {
        const QList<AiToolCall> found = AiCliSubscriptionBackend::extractToolCallsFromText(
            QStringLiteral("<tool_call>%1</tool_call>").arg(payload));
        if (found.size() != 1) return false;
        if (!offered.contains(found.first().name)) {
            if (unoffered.isEmpty()) unoffered = found.first().name;
            return false;
        }
        calls.append(found.first());
        return true;
    };
    auto takeArray = [&](const QJsonArray &array) {
        bool all = !array.isEmpty();
        for (const QJsonValue &v : array) all = take(compactJson(v.toObject())) && all;
        return all;
    };

    // The whole message is one JSON value, possibly in a fence: small models answer so instead of a native call.
    QString whole = source.trimmed();
    static const QRegularExpression fenceRe(QStringLiteral("^```[A-Za-z_]*[ \\t]*\\r?\\n([\\s\\S]*?)\\r?\\n?```$"));
    const QRegularExpressionMatch fence = fenceRe.match(whole);
    if (fence.hasMatch()) whole = fence.captured(1).trimmed();
    const QJsonDocument doc = QJsonDocument::fromJson(whole.toUtf8());
    if (!doc.isNull()) {
        static const QSet<QString> callKeys{"name", "arguments", "parameters", "id", "type"};
        const QJsonArray array = doc.isArray() ? doc.array() : QJsonArray{doc.object()};
        bool shaped = !array.isEmpty();
        for (const QJsonValue &v : array) {
            const QJsonObject o = v.toObject();
            shaped = shaped && offered.contains(o.value("name").toString()) &&
                     (o.value("arguments").isObject() || o.value("parameters").isObject());
            for (const QString &key : o.keys()) shaped = shaped && callKeys.contains(key);
        }
        if (shaped && takeArray(array)) {
            if (cleanTextOut) cleanTextOut->clear();
            return calls;
        }
        return {};
    }

    const QString text = fence.hasMatch() ? whole : source;
    static const QRegularExpression tokenRe(QStringLiteral(
        "(?:^|\\n)[ \\t]*(?<fence>```|~~~)|(?<code>`)|(?:^|\\n)[ \\t]*(?<quote>>)"
        "|(?<open><tool_call>|\\[TOOL_REQUEST\\]|\\[TOOL_CALLS\\]|<\\|python_tag\\|>)|(?<fn><function=)(?=[A-Za-z_])"));
    static const QRegularExpression closeRe(QStringLiteral("\\G\\s*(?:</tool_call>|\\[END_TOOL_REQUEST\\]|<\\|eom_id\\|>|<\\|eot_id\\|>)?"));
    static const QRegularExpression mistralNameRe(QStringLiteral("\\G\\s*([A-Za-z_][\\w-]*)\\s*(?:\\[ARGS\\]\\s*)?(?=\\{)"));
    static const QRegularExpression xmlCallRe(QStringLiteral("\\G\\s*<function=([\\w-]+)>([\\s\\S]*?)</function>"));
    static const QRegularExpression xmlParamRe(QStringLiteral("<parameter=([\\w-]+)>\\r?\\n?([\\s\\S]*?)\\r?\\n?</parameter>"));
    const auto anchored = QRegularExpression::AnchorAtOffsetMatchOption;
    const auto normal = QRegularExpression::NormalMatch;

    QString clean;
    int pos = 0;
    int from = 0;
    while (pos < text.size()) {
        const QRegularExpressionMatch m = tokenRe.match(text, pos);
        if (!m.hasMatch()) break;
        if (!m.captured(QStringLiteral("fence")).isEmpty()) {
            const int end = text.indexOf(m.captured(QStringLiteral("fence")), m.capturedEnd());
            pos = end < 0 ? text.size() : end + 3;
            continue;
        }
        if (!m.captured(QStringLiteral("quote")).isEmpty()) {
            const int end = text.indexOf(QLatin1Char('\n'), m.capturedEnd());
            pos = end < 0 ? text.size() : end;
            continue;
        }
        if (!m.captured(QStringLiteral("code")).isEmpty()) {
            const int line = text.indexOf(QLatin1Char('\n'), m.capturedEnd());
            const int end = text.indexOf(QLatin1Char('`'), m.capturedEnd());
            pos = end >= 0 && (line < 0 || end < line) ? end + 1 : m.capturedEnd();
            continue;
        }

        const QString open = m.captured(QStringLiteral("open"));
        const bool bareFunction = open.isEmpty();
        const int start = bareFunction ? m.capturedStart(QStringLiteral("fn")) : m.capturedStart(QStringLiteral("open"));
        const int body = bareFunction ? start : m.capturedEnd();
        int end = -1; // position after an accepted call
        const QRegularExpressionMatch xml = xmlCallRe.match(text, body, normal, anchored);
        int brace = body;
        while (brace < text.size() && text.at(brace).isSpace()) ++brace;
        const QRegularExpressionMatch named = mistralNameRe.match(text, body, normal, anchored);
        if (xml.hasMatch()) {
            const QString inner = xml.captured(2);
            QJsonObject args = QJsonDocument::fromJson(inner.trimmed().toUtf8()).object();
            for (auto it = xmlParamRe.globalMatch(inner); it.hasNext();) {
                const QRegularExpressionMatch p = it.next();
                // Numbers, booleans and nested values are written as JSON, plain text is not.
                const QJsonArray parsed = QJsonDocument::fromJson("[" + p.captured(2).toUtf8() + "]").array();
                args.insert(p.captured(1), parsed.size() == 1 ? parsed.first() : QJsonValue(p.captured(2)));
            }
            if (take(compactJson(QJsonObject{{"name", xml.captured(1)}, {"arguments", args}}))) end = xml.capturedEnd();
        } else if (!bareFunction && brace < text.size() && text.at(brace) == QLatin1Char('[')) {
            // The parser reports where the array ends only by an error, so closing brackets are tried in turn.
            for (int c = text.indexOf(QLatin1Char(']'), brace); c >= 0 && end < 0; c = text.indexOf(QLatin1Char(']'), c + 1)) {
                const QJsonDocument array = QJsonDocument::fromJson(text.mid(brace, c + 1 - brace).toUtf8());
                if (!array.isArray()) continue;
                if (!takeArray(array.array())) break;
                end = c + 1;
            }
        } else if (!bareFunction && (named.hasMatch() || (brace < text.size() && text.at(brace) == QLatin1Char('{')))) {
            const int object = named.hasMatch() ? named.capturedEnd() : brace;
            int stop = AiCliSubscriptionBackend::jsonObjectEnd(text, object);
            if (stop < 0) {
                const int closing = text.indexOf(QRegularExpression(QStringLiteral("</tool_call>|\\[END_TOOL_REQUEST\\]")), object);
                stop = closing < 0 ? text.size() : closing;
            }
            QString payload = text.mid(object, stop - object);
            if (named.hasMatch()) {
                payload = QStringLiteral("{\"name\":\"%1\",\"arguments\":%2}").arg(named.captured(1), payload);
            }
            if (take(payload)) end = stop;
        }
        if (end < 0) {
            pos = m.capturedEnd();
            continue;
        }
        clean += text.mid(from, start - from);
        pos = from = closeRe.match(text, end, normal, anchored).capturedEnd();
    }
    clean += text.mid(from);
    if (unofferedNameOut && calls.isEmpty()) *unofferedNameOut = unoffered;
    if (!calls.isEmpty() && cleanTextOut) *cleanTextOut = clean.trimmed();
    return calls;
}
