#ifndef AIMESSAGEDIALECT_H
#define AIMESSAGEDIALECT_H

#include "AiCore_global.h"
#include "AiLlmClient.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

/// Rewrites chat-completions messages for servers and chat templates that accept only a part of the format.
/// Every function is independent of the provider name; AiLlmClient decides which ones a server needs.
class AICORE_EXPORT AiMessageDialect
{
public:
    /// Text of a message content given as a string or as an array of parts. `thinkingOut` receives the text of
    /// Mistral "thinking" parts.
    static QString contentText(const QJsonValue &content, QString *thinkingOut = nullptr);

    /// One system message at the beginning: chat templates and GigaChat refuse a second one.
    static QJsonArray singleSystem(const QJsonArray &messages);
    /// Replaces images with a note, so that the model knows about them and does not invent their content.
    static QJsonArray withoutImages(const QJsonArray &messages, bool *changedOut = nullptr);
    static bool hasImages(const QJsonArray &messages);
    /// The system text becomes the beginning of the first user message (Gemma 2 and similar templates).
    static QJsonArray systemInUser(const QJsonArray &messages);
    /// Joins neighbouring messages of one role; the first message after the system one is from the user.
    static QJsonArray alternatingRoles(const QJsonArray &messages);
    /// Tool-call ids another provider produced, replaced by ids the target accepts. `mistral` asks for exactly nine
    /// letters or digits, otherwise the Claude rule ^[a-zA-Z0-9_-]+$ applies. Equal ids stay equal.
    static QJsonArray acceptableCallIds(const QJsonArray &messages, bool mistral);
    /// GigaChat history: function_call with an object in arguments, results in the "function" role.
    static QJsonArray toGigaChat(const QJsonArray &messages);

    /// For a server without tool support: declarations go to the system message, calls and results become text.
    static void toTextTools(QJsonObject &body);
    /// Finds calls the model wrote as text (Hermes/Qwen tags, LM Studio, Mistral, Llama 3.1, Qwen3-Coder). Only names
    /// from `offeredTools` count, and nothing inside code, quotes or examples does. `unofferedNameOut` receives the
    /// name of an explicit call to a tool that was not offered.
    static QList<AiToolCall> textToolCalls(const QString &text, const QJsonArray &offeredTools,
                                           QString *cleanTextOut, QString *unofferedNameOut = nullptr);
};

#endif // AIMESSAGEDIALECT_H
