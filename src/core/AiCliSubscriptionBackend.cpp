#include "AiCliSubscriptionBackend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace {

QString compactToolSchemaLine(const QJsonObject &toolObj)
{
    const QJsonObject fn = toolObj.value(QStringLiteral("function")).toObject();
    const QString name = fn.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) return QString();
    QString desc = fn.value(QStringLiteral("description")).toString().simplified();
    if (desc.size() > 260) {
        desc = desc.left(257) + QStringLiteral("...");
    }
    const QByteArray paramsJson = QJsonDocument(fn.value(QStringLiteral("parameters")).toObject()).toJson(QJsonDocument::Compact);
    return QStringLiteral("- %1: %2\n  params: %3").arg(name, desc, QString::fromUtf8(paramsJson));
}

QString extractMessageTextSanitized(const QJsonValue &contentVal)
{
    if (contentVal.isString()) {
        return contentVal.toString();
    }
    if (!contentVal.isArray()) {
        return QString();
    }
    QStringList parts;
    for (const QJsonValue &v : contentVal.toArray()) {
        const QJsonObject part = v.toObject();
        const QString ptype = part.value(QStringLiteral("type")).toString();
        if (ptype == QLatin1String("text") || ptype == QLatin1String("input_text")) {
            const QString t = part.value(QStringLiteral("text")).toString();
            if (!t.isEmpty()) parts.append(t);
        } else if (ptype == QLatin1String("image_url")) {
            parts.append(QStringLiteral("[Изображение опущено при передаче через текстовый CLI-мост]"));
        }
    }
    return parts.join(QLatin1Char('\n'));
}

QString stripCodeFencesIfAny(QString s)
{
    s = s.trimmed();
    if (s.startsWith(QStringLiteral("```"))) {
        const int nl = s.indexOf(QLatin1Char('\n'));
        if (nl > 0) {
            s = s.mid(nl + 1);
        } else {
            s.remove(0, 3);
        }
        const int closeFence = s.lastIndexOf(QStringLiteral("```"));
        if (closeFence >= 0) {
            s = s.left(closeFence);
        }
        s = s.trimmed();
    }
    return s;
}

#ifdef Q_OS_WIN
void killProcessTreeRecursive(DWORD parentPid)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ParentProcessID == parentPid && pe.th32ProcessID != parentPid) {
                    killProcessTreeRecursive(pe.th32ProcessID);
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    HANDLE hProc = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, parentPid);
    if (hProc) {
        TerminateProcess(hProc, 1);
        WaitForSingleObject(hProc, 200);
        CloseHandle(hProc);
    }
}
#endif

} // namespace

bool AiCliSubscriptionBackend::isCliProvider(AiProviderType type)
{
    return type == AiProviderType::ClaudeCli ||
           type == AiProviderType::CodexCli ||
           type == AiProviderType::GeminiCli;
}

QString AiCliSubscriptionBackend::executableBaseName(AiProviderType type)
{
    switch (type) {
    case AiProviderType::ClaudeCli: return QStringLiteral("claude");
    case AiProviderType::CodexCli:  return QStringLiteral("codex");
    case AiProviderType::GeminiCli: return QStringLiteral("gemini");
    default:                        return QString();
    }
}

QString AiCliSubscriptionBackend::resolveExecutable(AiProviderType type, const QString &customPath)
{
    const QString custom = customPath.trimmed();
    if (!custom.isEmpty()) {
        // Ignore accidental HTTP URL leftovers if the user switched from an API provider
        if (!custom.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive) &&
            !custom.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
            const QFileInfo fi(custom);
            if (fi.exists() && fi.isFile()) {
                return fi.absoluteFilePath();
            }
            const QString foundCustom = QStandardPaths::findExecutable(custom);
            if (!foundCustom.isEmpty()) {
                return foundCustom;
            }
        }
        // When user explicitly wrote a filesystem path that does not exist, do not silently fall back to another binary
        if (custom.contains(QLatin1Char('/')) || custom.contains(QLatin1Char('\\')) || custom.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive) ||
            custom.endsWith(QLatin1String(".cmd"), Qt::CaseInsensitive) || custom.endsWith(QLatin1String(".bat"), Qt::CaseInsensitive)) {
            return QString();
        }
    }

    const QString base = executableBaseName(type);
    if (base.isEmpty()) {
        return QString();
    }

    const QStringList candidates = {
        base,
        base + QStringLiteral(".exe"),
        base + QStringLiteral(".cmd"),
        base + QStringLiteral(".bat")
    };
    for (const QString &cand : candidates) {
        const QString found = QStandardPaths::findExecutable(cand);
        if (!found.isEmpty()) {
            return found;
        }
    }

    QStringList searchDirs;
#ifdef Q_OS_WIN
    const QString appData = qEnvironmentVariable("APPDATA");
    const QString localAppData = qEnvironmentVariable("LOCALAPPDATA");
    const QString userProfile = qEnvironmentVariable("USERPROFILE");
    const QString programFiles = qEnvironmentVariable("PROGRAMFILES");
    if (!appData.isEmpty()) searchDirs << QDir(appData).filePath(QStringLiteral("npm"));
    if (!localAppData.isEmpty()) {
        searchDirs << QDir(localAppData).filePath(QStringLiteral("Programs/%1").arg(base));
        searchDirs << QDir(localAppData).filePath(QStringLiteral("Microsoft/WinGet/Links"));
    }
    if (!userProfile.isEmpty()) {
        searchDirs << QDir(userProfile).filePath(QStringLiteral(".local/bin"));
        searchDirs << QDir(userProfile).filePath(QStringLiteral(".local/node"));
        searchDirs << QDir(userProfile).filePath(QStringLiteral(".claude/local"));
    }
    if (!programFiles.isEmpty()) {
        searchDirs << QDir(programFiles).filePath(QStringLiteral("nodejs"));
    }
#else
    const QString home = QDir::homePath();
    searchDirs << QDir(home).filePath(QStringLiteral(".local/bin"))
               << QDir(home).filePath(QStringLiteral(".npm-global/bin"))
               << QStringLiteral("/usr/local/bin")
               << QStringLiteral("/opt/homebrew/bin");
#endif

    for (const QString &dir : searchDirs) {
        const QString found = QStandardPaths::findExecutable(base, QStringList{dir});
        if (!found.isEmpty()) {
            return found;
        }
    }

    return QString();
}

QString AiCliSubscriptionBackend::cliInstallHint(AiProviderType type)
{
    switch (type) {
    case AiProviderType::ClaudeCli:
        return QStringLiteral(
            "Установите Claude Code CLI: npm install -g @anthropic-ai/claude-code\n"
            "Затем выполните вход по подписке Pro/Max в терминале: claude login");
    case AiProviderType::CodexCli:
        return QStringLiteral(
            "Установите OpenAI Codex CLI: npm install -g @openai/codex\n"
            "Затем выполните вход по подписке ChatGPT Plus/Pro в терминале: codex login");
    case AiProviderType::GeminiCli:
        return QStringLiteral(
            "Установите Gemini CLI: npm install -g @google/gemini-cli\n"
            "Затем запустите «gemini» в терминале и войдите через свой Google-аккаунт.");
    default:
        return QString();
    }
}

QList<AiModelInfo> AiCliSubscriptionBackend::loadCodexModelsCache(const QString &overrideCachePath)
{
    QStringList candidatePaths;
    if (!overrideCachePath.trimmed().isEmpty()) {
        candidatePaths << overrideCachePath.trimmed();
    } else {
        const QString codexHome = qEnvironmentVariable("CODEX_HOME").trimmed();
        if (!codexHome.isEmpty()) {
            candidatePaths << QDir(codexHome).filePath(QStringLiteral("models_cache.json"));
        }
        candidatePaths << QDir(QDir::homePath()).filePath(QStringLiteral(".codex/models_cache.json"));
    }

    QFile cacheFile;
    for (const QString &p : candidatePaths) {
        if (QFileInfo::exists(p)) {
            cacheFile.setFileName(p);
            break;
        }
    }
    if (cacheFile.fileName().isEmpty() || !cacheFile.open(QIODevice::ReadOnly)) {
        return {};
    }

    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(cacheFile.readAll(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        return {};
    }

    const QJsonArray arr = doc.object().value(QStringLiteral("models")).toArray();
    QList<AiModelInfo> visibleModels;
    QList<AiModelInfo> allModels;
    QSet<QString> seen;

    for (const QJsonValue &v : arr) {
        const QJsonObject m = v.toObject();
        const QString slug = m.value(QStringLiteral("slug")).toString().trimmed();
        if (slug.isEmpty() || seen.contains(slug)) continue;
        seen.insert(slug);
        int ctx = m.value(QStringLiteral("context_window")).toInt(0);
        if (ctx < 4096) ctx = 272000;
        const AiModelInfo info{slug, false, ctx};
        allModels.append(info);
        const QString vis = m.value(QStringLiteral("visibility")).toString().trimmed().toLower();
        if (vis != QLatin1String("hide")) {
            visibleModels.append(info);
        }
    }
    return !visibleModels.isEmpty() ? visibleModels : allModels;
}

QList<AiModelInfo> AiCliSubscriptionBackend::defaultModels(AiProviderType type)
{
    auto readJsonSettingModel = [](const QString &relPath) -> QString {
        QFile f(QDir(QDir::homePath()).filePath(relPath));
        if (!f.open(QIODevice::ReadOnly)) return QString();
        const QJsonDocument d = QJsonDocument::fromJson(f.readAll());
        return d.isObject() ? d.object().value(QStringLiteral("model")).toString().trimmed() : QString();
    };

    switch (type) {
    case AiProviderType::ClaudeCli: {
        QList<AiModelInfo> list{
            {QStringLiteral("auto"), false, 200000},
            {QStringLiteral("sonnet"), false, 200000},
            {QStringLiteral("opus"), false, 200000},
            {QStringLiteral("haiku"), false, 200000},
            {QStringLiteral("claude-sonnet-4-5"), false, 200000},
            {QStringLiteral("claude-opus-4-5"), false, 200000}
        };
        const QString configured = readJsonSettingModel(QStringLiteral(".claude/settings.json"));
        if (!configured.isEmpty()) {
            bool exists = false;
            for (const auto &mi : list) {
                if (mi.id == configured) { exists = true; break; }
            }
            if (!exists) list.insert(1, AiModelInfo{configured, false, 200000});
        }
        return list;
    }
    case AiProviderType::CodexCli: {
        QList<AiModelInfo> list{{QStringLiteral("auto"), false, 272000}};
        QList<AiModelInfo> cached = loadCodexModelsCache();
        if (cached.isEmpty()) {
            cached = {
                {QStringLiteral("gpt-6.3-astra"), false, 272000},
                {QStringLiteral("gpt-6.2-sol"), false, 500000},
                {QStringLiteral("gpt-5.3-codex"), false, 272000},
                {QStringLiteral("o4-mini"), false, 200000}
            };
        }
        for (const auto &mi : cached) {
            if (mi.id.compare(QLatin1String("auto"), Qt::CaseInsensitive) != 0) {
                list.append(mi);
            }
        }
        return list;
    }
    case AiProviderType::GeminiCli: {
        QList<AiModelInfo> list{
            {QStringLiteral("auto"), false, 1000000},
            {QStringLiteral("gemini-2.5-pro"), false, 1000000},
            {QStringLiteral("gemini-2.5-flash"), false, 1000000},
            {QStringLiteral("gemini-2.5-flash-lite"), false, 1000000}
        };
        const QString configured = readJsonSettingModel(QStringLiteral(".gemini/settings.json"));
        if (!configured.isEmpty()) {
            bool exists = false;
            for (const auto &mi : list) {
                if (mi.id == configured) { exists = true; break; }
            }
            if (!exists) list.insert(1, AiModelInfo{configured, false, 1000000});
        }
        return list;
    }
    default:
        return {};
    }
}

QStringList AiCliSubscriptionBackend::buildArguments(const AiProviderProfile &profile,
                                                     bool isTest,
                                                     AiReasoningEffort reasoningEffort)
{
    Q_UNUSED(isTest);
    QStringList args;
    QString model = profile.model.trimmed();
    if (model.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0) {
        model.clear();
    }
    const QStringList extra = profile.extraParam.trimmed().isEmpty()
        ? QStringList()
        : QProcess::splitCommand(profile.extraParam.trimmed());

    switch (profile.provider) {
    case AiProviderType::ClaudeCli:
        args << QStringLiteral("-p")
             << QStringLiteral("--output-format") << QStringLiteral("stream-json")
             << QStringLiteral("--verbose")
             << QStringLiteral("--no-session-persistence")
             << QStringLiteral("--tools") << QString();
        if (!model.isEmpty()) {
            args << QStringLiteral("--model") << model;
        }
        args.append(extra);
        break;
    case AiProviderType::CodexCli:
        args << QStringLiteral("exec")
             << QStringLiteral("--json")
             << QStringLiteral("--ephemeral")
             << QStringLiteral("--color") << QStringLiteral("never")
             << QStringLiteral("--skip-git-repo-check")
             << QStringLiteral("--sandbox") << QStringLiteral("read-only")
             << QStringLiteral("--disable") << QStringLiteral("shell_tool")
             << QStringLiteral("--disable") << QStringLiteral("apps")
             << QStringLiteral("--disable") << QStringLiteral("browser_use")
             << QStringLiteral("-c") << QStringLiteral("approval_policy=never");
        if (reasoningEffort != AiReasoningEffort::Auto) {
            QString rLevel;
            switch (reasoningEffort) {
            case AiReasoningEffort::Off:
            case AiReasoningEffort::Low:    rLevel = QStringLiteral("low"); break;
            case AiReasoningEffort::Medium: rLevel = QStringLiteral("medium"); break;
            case AiReasoningEffort::High:   rLevel = QStringLiteral("high"); break;
            default: break;
            }
            if (!rLevel.isEmpty()) {
                args << QStringLiteral("-c") << QStringLiteral("model_reasoning_effort=%1").arg(rLevel);
            }
        }
        if (!model.isEmpty()) {
            args << QStringLiteral("-m") << model;
        }
        args.append(extra);
        args << QStringLiteral("-");
        break;
    case AiProviderType::GeminiCli:
        args << QStringLiteral("--output-format") << QStringLiteral("stream-json");
        if (!model.isEmpty()) {
            args << QStringLiteral("-m") << model;
        }
        args.append(extra);
        break;
    default:
        break;
    }
    return args;
}

QString AiCliSubscriptionBackend::buildPromptForCli(const QJsonArray &openAiMessages,
                                                    const QJsonArray &openAiTools,
                                                    bool isTest)
{
    if (isTest) {
        return QStringLiteral("Ответь одним словом: OK");
    }

    QStringList sections;
    QStringList systemParts;
    QStringList historyParts;

    for (const QJsonValue &v : openAiMessages) {
        const QJsonObject msg = v.toObject();
        const QString role = msg.value(QStringLiteral("role")).toString().trimmed().toLower();
        const QString text = extractMessageTextSanitized(msg.value(QStringLiteral("content")));
        if (role == QLatin1String("system")) {
            if (!text.trimmed().isEmpty()) {
                systemParts.append(text.trimmed());
            }
        } else if (role == QLatin1String("user")) {
            historyParts.append(QStringLiteral("[ПОЛЬЗОВАТЕЛЬ]\n%1").arg(text));
        } else if (role == QLatin1String("assistant")) {
            QString block = text;
            const QJsonArray tcalls = msg.value(QStringLiteral("tool_calls")).toArray();
            if (!tcalls.isEmpty()) {
                QStringList tcLines;
                for (const QJsonValue &tv : tcalls) {
                    const QJsonObject tc = tv.toObject();
                    const QJsonObject fn = tc.value(QStringLiteral("function")).toObject();
                    QJsonObject callObj{
                        {QStringLiteral("name"), fn.value(QStringLiteral("name")).toString()},
                        {QStringLiteral("arguments"), QJsonDocument::fromJson(fn.value(QStringLiteral("arguments")).toString().toUtf8()).object()}
                    };
                    if (callObj.value(QStringLiteral("arguments")).toObject().isEmpty()) {
                        const QString rawArgs = fn.value(QStringLiteral("arguments")).toString().trimmed();
                        if (!rawArgs.isEmpty() && rawArgs != QLatin1String("{}")) {
                            callObj.insert(QStringLiteral("arguments_raw"), rawArgs);
                        }
                    }
                    tcLines.append(QStringLiteral("<tool_call>%1</tool_call>")
                                       .arg(QString::fromUtf8(QJsonDocument(callObj).toJson(QJsonDocument::Compact))));
                }
                if (!block.isEmpty()) block += QLatin1Char('\n');
                block += tcLines.join(QLatin1Char('\n'));
            }
            historyParts.append(QStringLiteral("[АССИСТЕНТ]\n%1").arg(block));
        } else if (role == QLatin1String("tool")) {
            const QString tname = msg.value(QStringLiteral("name")).toString();
            const QString callId = msg.value(QStringLiteral("tool_call_id")).toString();
            historyParts.append(QStringLiteral("[РЕЗУЛЬТАТ ИНСТРУМЕНТА name=%1 id=%2]\n%3")
                                    .arg(tname, callId, text));
        }
    }

    if (!systemParts.isEmpty()) {
        sections.append(QStringLiteral("### СИСТЕМНЫЕ ИНСТРУКЦИИ ###\n%1").arg(systemParts.join(QStringLiteral("\n\n"))));
    }

    if (!openAiTools.isEmpty()) {
        QStringList toolLines;
        for (const QJsonValue &tv : openAiTools) {
            const QString line = compactToolSchemaLine(tv.toObject());
            if (!line.isEmpty()) toolLines.append(line);
        }
        sections.append(QStringLiteral(
            "### ДОСТУПНЫЕ ИНСТРУМЕНТЫ AICORE ###\n"
            "НЕ используй встроенные shell/file-инструменты самого CLI (если они доступны). "
            "Для работы с проектом, файлами, чертежами, Word/Excel/PDF используй ТОЛЬКО перечисленные ниже инструменты AiCore.\n"
            "Чтобы вызвать инструмент, выведи строго блок вида:\n"
            "<tool_call>{\"name\":\"tool_name\",\"arguments\":{\"param\":\"value\"}}</tool_call>\n"
            "Можно вывести несколько блоков <tool_call>...</tool_call> подряд. "
            "После вывода <tool_call> НЕ придумывай результат и немедленно завершай ответ — система передаст результат на следующем шаге.\n\n%1")
                            .arg(toolLines.join(QLatin1Char('\n'))));
    }

    if (!historyParts.isEmpty()) {
        sections.append(QStringLiteral("### ДИАЛОГ ###\n%1").arg(historyParts.join(QStringLiteral("\n\n"))));
    }

    sections.append(openAiTools.isEmpty()
        ? QStringLiteral("Сформируй следующий ответ ассистента.")
        : QStringLiteral(
              "Сформируй следующий ответ ассистента. "
              "ВАЖНО: если для выполнения запроса нужно создать/изменить/прочитать чертёж или документ, "
              "НЕ ограничивайся описанием намерения в тексте — обязательно выведи в ответе блок <tool_call>{\"name\":\"...\",\"arguments\":{...}}</tool_call>."));
    return sections.join(QStringLiteral("\n\n"));
}

QList<AiToolCall> AiCliSubscriptionBackend::extractToolCallsFromText(const QString &text, QString *cleanTextOut)
{
    static const QRegularExpression toolCallRe(
        QStringLiteral("<tool_call>\\s*([\\s\\S]*?)\\s*</tool_call>"),
        QRegularExpression::CaseInsensitiveOption);

    QList<AiToolCall> calls;
    QString clean;
    clean.reserve(text.size());

    int lastPos = 0;
    int callIdx = 0;
    auto it = toolCallRe.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        clean.append(text.mid(lastPos, m.capturedStart() - lastPos));
        lastPos = m.capturedEnd();

        const QString inner = stripCodeFencesIfAny(m.captured(1));
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(inner.toUtf8(), &perr);
        if (perr.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            const QString name = obj.value(QStringLiteral("name")).toString().trimmed();
            if (!name.isEmpty()) {
                ++callIdx;
                AiToolCall tc;
                tc.id = QStringLiteral("cli_call_%1").arg(callIdx);
                tc.name = name;
                const QJsonValue argsVal = obj.value(QStringLiteral("arguments"));
                if (argsVal.isObject()) {
                    tc.arguments = argsVal.toObject();
                } else if (argsVal.isString()) {
                    QJsonParseError aerr{};
                    const QJsonDocument adoc = QJsonDocument::fromJson(argsVal.toString().toUtf8(), &aerr);
                    if (aerr.error == QJsonParseError::NoError && adoc.isObject()) {
                        tc.arguments = adoc.object();
                    } else if (!argsVal.toString().trimmed().isEmpty()) {
                        tc.argumentsParseFailed = true;
                        tc.rawArgumentsSnippet = argsVal.toString().left(400);
                    }
                } else if (!argsVal.isUndefined() && !argsVal.isNull()) {
                    tc.argumentsParseFailed = true;
                    tc.rawArgumentsSnippet = inner.left(400);
                }
                calls.append(tc);
                continue;
            }
        }
        // Fallback malformed tool_call payload — still surface failed call so runner reports cleanly if name found
        const int nameKeyIdx = inner.indexOf(QStringLiteral("\"name\""));
        Q_UNUSED(nameKeyIdx);
        ++callIdx;
        AiToolCall bad;
        bad.id = QStringLiteral("cli_call_%1").arg(callIdx);
        bad.name = QStringLiteral("invalid_tool_call");
        bad.argumentsParseFailed = true;
        bad.rawArgumentsSnippet = inner.left(400);
        static const QRegularExpression nameRe(QStringLiteral("\"name\"\\s*:\\s*\"([^\"]+)\""));
        const QRegularExpressionMatch nm = nameRe.match(inner);
        if (nm.hasMatch()) {
            bad.name = nm.captured(1).trimmed();
        }
        calls.append(bad);
    }

    clean.append(text.mid(lastPos));
    if (cleanTextOut) {
        *cleanTextOut = clean.trimmed();
    }
    return calls;
}

QString AiCliSubscriptionBackend::formatCliError(AiProviderType type,
                                                 const QString &exePath,
                                                 int exitCode,
                                                 const QString &stdErr,
                                                 const QString &stdOut)
{
    QString combined;
    const QString errTrim = stdErr.trimmed();
    const QString outTrim = stdOut.trimmed();
    if (!outTrim.isEmpty() && !errTrim.isEmpty()) {
        // Put structured/error output first when stderr begins with verbose WARNING banners
        if (errTrim.startsWith(QLatin1String("WARNING:"), Qt::CaseInsensitive) &&
            !outTrim.startsWith(QLatin1String("{"), Qt::CaseInsensitive)) {
            combined = outTrim + QLatin1Char('\n') + errTrim;
        } else {
            combined = errTrim + QLatin1Char('\n') + outTrim;
        }
    } else {
        combined = !errTrim.isEmpty() ? errTrim : outTrim;
    }
    const QString low = combined.toLower();

    if (exePath.trimmed().isEmpty()) {
        return QStringLiteral("CLI для «%1» не найден в PATH.\n%2")
            .arg(AiLlmClient::providerTypeName(type), cliInstallHint(type));
    }

    if (low.contains(QLatin1String("not logged in")) ||
        low.contains(QLatin1String("please run `claude login`")) ||
        low.contains(QLatin1String("please login")) ||
        low.contains(QLatin1String("login required")) ||
        low.contains(QLatin1String("unauthorized")) ||
        low.contains(QLatin1String("authentication failed")) ||
        low.contains(QLatin1String("not authenticated")) ||
        low.contains(QLatin1String("sign in")) ||
        low.contains(QLatin1String("missing api key")) ||
        low.contains(QLatin1String("credentials"))) {
        return QStringLiteral("CLI не авторизован (%1).\n%2\n\nОтвет CLI: %3")
            .arg(QFileInfo(exePath).fileName(), cliInstallHint(type), combined.left(2000));
    }

    QString details = combined.left(4000);
    if (details.isEmpty()) {
        details = QStringLiteral("Процесс завершился с кодом %1 без вывода.").arg(exitCode);
    }
    return QStringLiteral("Ошибка запуска %1 (код %2): %3")
        .arg(QFileInfo(exePath).fileName())
        .arg(exitCode)
        .arg(details);
}

QString AiCliSubscriptionBackend::StreamAccumulator::filterStreamingToolTags(const QString &chunk)
{
    if (!suppressToolCallStream || chunk.isEmpty()) {
        return chunk;
    }

    QString input = streamTagHoldback + chunk;
    streamTagHoldback.clear();
    QString out;
    int pos = 0;

    while (pos < input.size()) {
        if (insideToolCallTag) {
            const int endIdx = input.indexOf(QStringLiteral("</tool_call>"), pos, Qt::CaseInsensitive);
            if (endIdx < 0) {
                // Keep only tail that could match partial closing tag
                const int keepTail = qMin(input.size() - pos, 16);
                streamTagHoldback = input.mid(input.size() - keepTail);
                break;
            }
            pos = endIdx + QStringLiteral("</tool_call>").size();
            insideToolCallTag = false;
            continue;
        }

        const int startIdx = input.indexOf(QStringLiteral("<tool_call>"), pos, Qt::CaseInsensitive);
        if (startIdx < 0) {
            // Check if trailing chars form a prefix of "<tool_call>"
            const QString target = QStringLiteral("<tool_call>");
            int partial = 0;
            for (int k = qMin(target.size() - 1, input.size() - pos); k >= 1; --k) {
                if (input.endsWith(target.left(k), Qt::CaseInsensitive)) {
                    partial = k;
                    break;
                }
            }
            out.append(input.mid(pos, input.size() - pos - partial));
            if (partial > 0) {
                streamTagHoldback = input.right(partial);
            }
            break;
        }

        out.append(input.mid(pos, startIdx - pos));
        pos = startIdx + QStringLiteral("<tool_call>").size();
        insideToolCallTag = true;
    }
    return out;
}

void AiCliSubscriptionBackend::StreamAccumulator::mergeUsageObject(const QJsonObject &u)
{
    const int inTok = u.value(QStringLiteral("input_tokens")).toInt(
        u.value(QStringLiteral("prompt_tokens")).toInt(0));
    const int outTok = u.value(QStringLiteral("output_tokens")).toInt(
        u.value(QStringLiteral("completion_tokens")).toInt(0));
    const int cacheRead = u.value(QStringLiteral("cache_read_input_tokens")).toInt(
        u.value(QStringLiteral("cached_input_tokens")).toInt(
            u.value(QStringLiteral("cached")).toInt(0)));
    const int totalTok = u.value(QStringLiteral("total_tokens")).toInt(0);

    if (inTok > 0) usage.promptTokens = inTok;
    if (outTok > 0) usage.completionTokens = outTok;
    if (cacheRead > 0) usage.cachedTokens = cacheRead;
    if (totalTok > 0) {
        usage.totalTokens = totalTok;
    } else if (usage.promptTokens + usage.completionTokens > 0) {
        usage.totalTokens = usage.promptTokens + usage.completionTokens;
    }
}

static QString extractCodexItemText(const QJsonObject &item)
{
    const QString direct = item.value(QStringLiteral("text")).toString();
    if (!direct.isEmpty()) {
        return direct;
    }
    QStringList parts;
    const QJsonArray summaryArr = item.value(QStringLiteral("summary")).toArray();
    for (const QJsonValue &sv : summaryArr) {
        if (sv.isString()) {
            const QString s = sv.toString();
            if (!s.isEmpty()) parts.append(s);
        } else if (sv.isObject()) {
            const QString s = sv.toObject().value(QStringLiteral("text")).toString();
            if (!s.isEmpty()) parts.append(s);
        }
    }
    const QJsonArray contentArr = item.value(QStringLiteral("content")).toArray();
    for (const QJsonValue &cv : contentArr) {
        if (cv.isString()) {
            const QString s = cv.toString();
            if (!s.isEmpty()) parts.append(s);
        } else if (cv.isObject()) {
            const QJsonObject co = cv.toObject();
            const QString s = co.value(QStringLiteral("text")).toString(
                co.value(QStringLiteral("output_text")).toString());
            if (!s.isEmpty()) parts.append(s);
        }
    }
    return parts.join(QLatin1Char('\n'));
}

AiCliSubscriptionBackend::StreamAccumulator::LineDelta
AiCliSubscriptionBackend::StreamAccumulator::feedStdoutLine(const QByteArray &rawLine)
{
    LineDelta delta;
    const QString lineStr = QString::fromUtf8(rawLine);
    rawStdout.append(lineStr);

    const QString trimmed = lineStr.trimmed();
    if (trimmed.isEmpty()) {
        if (!sawStructuredJson && !accumulatedText.isEmpty()) {
            accumulatedText.append(QLatin1Char('\n'));
            delta.textDelta = filterStreamingToolTags(QStringLiteral("\n"));
        }
        return delta;
    }

    if (!trimmed.startsWith(QLatin1Char('{'))) {
        if (!sawStructuredJson) {
            const QString piece = lineStr.endsWith(QLatin1Char('\n')) ? lineStr : (lineStr + QLatin1Char('\n'));
            accumulatedText.append(piece);
            delta.textDelta = filterStreamingToolTags(piece);
        }
        return delta;
    }

    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (!sawStructuredJson) {
            const QString piece = lineStr.endsWith(QLatin1Char('\n')) ? lineStr : (lineStr + QLatin1Char('\n'));
            accumulatedText.append(piece);
            delta.textDelta = filterStreamingToolTags(piece);
        }
        return delta;
    }

    sawStructuredJson = true;
    const QJsonObject obj = doc.object();
    const QString type = obj.value(QStringLiteral("type")).toString();

    // 1. Claude Code stream-json events
    if (type == QLatin1String("stream_event")) {
        const QJsonObject ev = obj.value(QStringLiteral("event")).toObject();
        if (ev.value(QStringLiteral("type")).toString() == QLatin1String("content_block_delta")) {
            const QJsonObject d = ev.value(QStringLiteral("delta")).toObject();
            const QString dt = d.value(QStringLiteral("type")).toString();
            if (dt == QLatin1String("text_delta")) {
                const QString txt = d.value(QStringLiteral("text")).toString();
                if (!txt.isEmpty()) {
                    sawTextDelta = true;
                    accumulatedText.append(txt);
                    delta.textDelta = filterStreamingToolTags(txt);
                }
            } else if (dt == QLatin1String("thinking_delta")) {
                const QString th = d.value(QStringLiteral("thinking")).toString();
                if (!th.isEmpty()) {
                    sawReasoningDelta = true;
                    accumulatedReasoning.append(th);
                    delta.reasoningDelta = th;
                }
            }
        }
        return delta;
    }

    if (type == QLatin1String("assistant")) {
        const QJsonObject msg = obj.value(QStringLiteral("message")).toObject();
        if (msg.contains(QStringLiteral("usage")) && msg.value(QStringLiteral("usage")).isObject()) {
            mergeUsageObject(msg.value(QStringLiteral("usage")).toObject());
        }
        const QJsonArray content = msg.value(QStringLiteral("content")).toArray();
        QString msgText;
        QString msgReasoning;
        for (const QJsonValue &cv : content) {
            const QJsonObject part = cv.toObject();
            const QString pt = part.value(QStringLiteral("type")).toString();
            if (pt == QLatin1String("text")) {
                msgText += part.value(QStringLiteral("text")).toString();
            } else if (pt == QLatin1String("thinking")) {
                msgReasoning += part.value(QStringLiteral("thinking")).toString();
            }
        }
        if (!sawTextDelta && !msgText.isEmpty()) {
            const QString sep = accumulatedText.isEmpty() ? QString() : QStringLiteral("\n\n");
            accumulatedText += sep + msgText;
            delta.textDelta = filterStreamingToolTags(sep + msgText);
        }
        if (!sawReasoningDelta && !msgReasoning.isEmpty()) {
            const QString sep = accumulatedReasoning.isEmpty() ? QString() : QStringLiteral("\n");
            accumulatedReasoning += sep + msgReasoning;
            delta.reasoningDelta = sep + msgReasoning;
        }
        return delta;
    }

    // 2. OpenAI Codex --json events
    if (type == QLatin1String("item.delta") ||
        type == QLatin1String("agent_message.delta") ||
        type == QLatin1String("response.output_text.delta") ||
        type == QLatin1String("response.reasoning_text.delta") ||
        type == QLatin1String("response.reasoning_summary_text.delta")) {
        const QJsonObject item = obj.value(QStringLiteral("item")).toObject();
        const QString itemType = item.value(QStringLiteral("type")).toString();
        const QString itemId = obj.value(QStringLiteral("item_id")).toString(item.value(QStringLiteral("id")).toString());
        QString txt = obj.value(QStringLiteral("delta")).toString();
        if (txt.isEmpty() && obj.value(QStringLiteral("delta")).isObject()) {
            txt = obj.value(QStringLiteral("delta")).toObject().value(QStringLiteral("text")).toString();
        }
        const bool isReason = (itemType == QLatin1String("reasoning")) ||
                              type.contains(QLatin1String("reasoning"));
        if (isReason) {
            if (!txt.isEmpty()) {
                sawReasoningDelta = true;
                if (!itemId.isEmpty()) streamedReasoningItemIds.insert(itemId);
                accumulatedReasoning.append(txt);
                delta.reasoningDelta = txt;
            }
        } else if (!txt.isEmpty()) {
            sawTextDelta = true;
            if (!itemId.isEmpty()) streamedTextItemIds.insert(itemId);
            accumulatedText.append(txt);
            delta.textDelta = filterStreamingToolTags(txt);
        }
        return delta;
    }

    if (type == QLatin1String("item.completed")) {
        const QJsonObject item = obj.value(QStringLiteral("item")).toObject();
        const QString itemType = item.value(QStringLiteral("type")).toString();
        const QString itemId = obj.value(QStringLiteral("item_id")).toString(item.value(QStringLiteral("id")).toString());
        if (itemType == QLatin1String("agent_message") || itemType == QLatin1String("message")) {
            const QString txt = extractCodexItemText(item).trimmed();
            const bool alreadyStreamed = !itemId.isEmpty()
                ? streamedTextItemIds.contains(itemId)
                : (sawTextDelta && !txt.isEmpty() && accumulatedText.trimmed().endsWith(txt));
            if (!alreadyStreamed && !txt.isEmpty()) {
                const QString sep = accumulatedText.isEmpty() ? QString() : QStringLiteral("\n\n");
                accumulatedText += sep + txt;
                delta.textDelta = filterStreamingToolTags(sep + txt);
            }
        } else if (itemType == QLatin1String("reasoning")) {
            const QString th = extractCodexItemText(item).trimmed();
            const bool alreadyStreamed = !itemId.isEmpty()
                ? streamedReasoningItemIds.contains(itemId)
                : (sawReasoningDelta && !th.isEmpty() && accumulatedReasoning.trimmed().endsWith(th));
            if (!alreadyStreamed && !th.isEmpty()) {
                const QString sep = accumulatedReasoning.isEmpty() ? QString() : QStringLiteral("\n");
                accumulatedReasoning += sep + th;
                delta.reasoningDelta = sep + th;
            }
        }
        return delta;
    }

    if (type == QLatin1String("turn.completed")) {
        if (obj.contains(QStringLiteral("usage")) && obj.value(QStringLiteral("usage")).isObject()) {
            mergeUsageObject(obj.value(QStringLiteral("usage")).toObject());
        }
        return delta;
    }

    // 3. Gemini CLI stream-json events
    if (type == QLatin1String("message")) {
        const QString role = obj.value(QStringLiteral("role")).toString();
        if (role == QLatin1String("assistant") || role == QLatin1String("model")) {
            const QString txt = obj.value(QStringLiteral("content")).toString();
            const bool isDelta = obj.value(QStringLiteral("delta")).toBool(true);
            if (!txt.isEmpty()) {
                if (isDelta) {
                    accumulatedText.append(txt);
                    delta.textDelta = filterStreamingToolTags(txt);
                } else if (accumulatedText.isEmpty()) {
                    accumulatedText = txt;
                    delta.textDelta = filterStreamingToolTags(txt);
                }
            }
        }
        return delta;
    }

    if (type == QLatin1String("thought") || type == QLatin1String("reasoning")) {
        const QString th = obj.value(QStringLiteral("content")).toString(obj.value(QStringLiteral("text")).toString());
        if (!th.isEmpty()) {
            accumulatedReasoning.append(th);
            delta.reasoningDelta = th;
        }
        return delta;
    }

    // 4. Unified result / error events across CLIs
    if (type == QLatin1String("result")) {
        if (obj.contains(QStringLiteral("usage")) && obj.value(QStringLiteral("usage")).isObject()) {
            mergeUsageObject(obj.value(QStringLiteral("usage")).toObject());
        }
        if (obj.contains(QStringLiteral("stats")) && obj.value(QStringLiteral("stats")).isObject()) {
            mergeUsageObject(obj.value(QStringLiteral("stats")).toObject());
        }
        if (obj.contains(QStringLiteral("total_cost_usd"))) {
            const double c = obj.value(QStringLiteral("total_cost_usd")).toDouble(-1.0);
            if (c >= 0.0) usage.costUsd = c;
        }
        const bool isErr = obj.value(QStringLiteral("is_error")).toBool(false) ||
                           obj.value(QStringLiteral("status")).toString().compare(QLatin1String("error"), Qt::CaseInsensitive) == 0;
        const QString resText = obj.contains(QStringLiteral("result"))
            ? obj.value(QStringLiteral("result")).toString()
            : obj.value(QStringLiteral("response")).toString();
        if (isErr) {
            if (!resText.isEmpty()) errorText = resText;
        } else if (accumulatedText.isEmpty() && !resText.isEmpty()) {
            accumulatedText = resText;
            delta.textDelta = filterStreamingToolTags(resText);
        }
        return delta;
    }

    if (type == QLatin1String("error") || type == QLatin1String("turn.failed")) {
        if (obj.value(QStringLiteral("error")).isObject()) {
            errorText = obj.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
        }
        if (errorText.isEmpty()) {
            errorText = obj.value(QStringLiteral("message")).toString();
        }
        return delta;
    }

    return delta;
}

AiLlmResponse AiCliSubscriptionBackend::StreamAccumulator::finalizeResponse(int exitCode,
                                                                            const QString &stdErr,
                                                                            const QString &exePath) const
{
    AiLlmResponse resp;
    resp.usage = usage;
    resp.reasoning = accumulatedReasoning.trimmed();

    QString cleanContent;
    resp.toolCalls = extractToolCallsFromText(accumulatedText, &cleanContent);

    if (!errorText.isEmpty() && cleanContent.isEmpty() && resp.toolCalls.isEmpty()) {
        resp.ok = false;
        resp.error = formatCliError(provider, exePath, exitCode, errorText, stdErr);
        return resp;
    }

    if (exitCode != 0 && cleanContent.isEmpty() && resp.toolCalls.isEmpty()) {
        resp.ok = false;
        resp.error = formatCliError(provider, exePath, exitCode, stdErr, rawStdout);
        return resp;
    }

    if (cleanContent.isEmpty() && resp.toolCalls.isEmpty()) {
        resp.ok = false;
        resp.error = formatCliError(provider, exePath, exitCode, stdErr, QStringLiteral("CLI вернул пустой ответ."));
        return resp;
    }

    resp.ok = true;
    resp.content = cleanContent;

    QJsonObject rawMsg{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), resp.content}
    };
    if (!resp.toolCalls.isEmpty()) {
        QJsonArray tcArr;
        for (const auto &tc : resp.toolCalls) {
            tcArr.append(QJsonObject{
                {QStringLiteral("id"), tc.id},
                {QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"), QJsonObject{
                    {QStringLiteral("name"), tc.name},
                    {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))}
                }}
            });
        }
        rawMsg.insert(QStringLiteral("tool_calls"), tcArr);
    }
    resp.rawAssistantMessage = rawMsg;
    return resp;
}

void AiCliSubscriptionBackend::startCliProcess(QProcess *proc,
                                               const QString &exePath,
                                               const QStringList &cliArgs)
{
    if (!proc) return;
#ifdef Q_OS_WIN
    const QString lower = exePath.trimmed().toLower();
    if (lower.endsWith(QLatin1String(".cmd")) || lower.endsWith(QLatin1String(".bat"))) {
        QStringList wrappedArgs;
        wrappedArgs << QStringLiteral("/d") << QStringLiteral("/c") << exePath;
        wrappedArgs.append(cliArgs);
        proc->start(QStringLiteral("cmd.exe"), wrappedArgs, QIODevice::ReadWrite);
        return;
    }
#endif
    proc->start(exePath, cliArgs, QIODevice::ReadWrite);
}

void AiCliSubscriptionBackend::terminateProcessTree(QProcess *proc)
{
    if (!proc) return;
#ifdef Q_OS_WIN
    const qint64 pid = proc->processId();
    if (pid > 0) {
        killProcessTreeRecursive(static_cast<DWORD>(pid));
        proc->waitForFinished(150);
        return;
    }
#endif
    proc->terminate();
    if (!proc->waitForFinished(150)) {
        proc->kill();
        proc->waitForFinished(150);
    }
}
