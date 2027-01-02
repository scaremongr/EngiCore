#include "AiCliSubscriptionBackend.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUuid>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace {

enum class CliSchemaDescMode {
    ShortAll,
    CriticalOnly,
    Minimal
};

bool isCriticalCliField(const QString &propName, const QString &desc, const QJsonObject &schema, bool minimalOnly)
{
    const QString p = propName.toLower();
    const QString d = desc.toLower();
    if (p == QLatin1String("cad_script") || p == QLatin1String("scale") ||
        p == QLatin1String("scale_denominator") ||
        d.contains(QLatin1String("0-based")) || d.contains(QLatin1String("1-based")) ||
        d.contains(QLatin1String("1:")) ||
        p.endsWith(QLatin1String("_mm")) || p.endsWith(QLatin1String("_deg")) ||
        p.endsWith(QLatin1String("_sec")) || p.endsWith(QLatin1String("_ms"))) {
        return true;
    }
    if (minimalOnly) {
        return false;
    }
    if (schema.contains(QStringLiteral("enum"))) return true;
    const QString t = schema.value(QStringLiteral("type")).toString();
    if (t == QLatin1String("object") && !schema.contains(QStringLiteral("properties"))) return true;
    if (t == QLatin1String("array") && !schema.contains(QStringLiteral("items"))) return true;
    return p == QLatin1String("action") || p == QLatin1String("mode") ||
           p == QLatin1String("format") || p == QLatin1String("encoding") ||
           p == QLatin1String("standard_profile") || p == QLatin1String("standards_profile") ||
           p == QLatin1String("bbox") || p == QLatin1String("base_point") ||
           p == QLatin1String("start_page") || p == QLatin1String("max_pages") ||
           p == QLatin1String("units") || p == QLatin1String("paper_units") ||
           d.contains(QLatin1String("(mm)")) || d.contains(QLatin1String("in mm")) ||
           d.contains(QLatin1String("millimeter")) || d.contains(QLatin1String("degree"));
}

QString cliMicroHint(const QString &propName, const QString &rawDesc, int maxChars)
{
    QString d = rawDesc.simplified();
    if (propName == QLatin1String("cad_script")) {
        return QStringLiteral("JS CAD; API: get_domain_guide(topic='cad_script')");
    }
    if (d.size() > maxChars) {
        const int sp = d.lastIndexOf(QLatin1Char(' '), maxChars - 3);
        d = (sp > 12 ? d.left(sp) : d.left(maxChars - 3)) + QStringLiteral("...");
    }
    return d;
}

QJsonObject compactSchemaForCli(const QJsonObject &schema, int depth, CliSchemaDescMode mode, const QString &propName = QString())
{
    QJsonObject out;
    for (const char *k : {"type", "required", "enum", "additionalProperties"}) {
        const QString key = QLatin1String(k);
        if (schema.contains(key)) {
            out.insert(key, schema.value(key));
        }
    }
    if (depth < 2 && schema.contains(QStringLiteral("description"))) {
        const QString rawDesc = schema.value(QStringLiteral("description")).toString();
        bool keep = false;
        int cap = 56;
        if (mode == CliSchemaDescMode::ShortAll) {
            keep = !rawDesc.trimmed().isEmpty();
            cap = 56;
        } else if (mode == CliSchemaDescMode::CriticalOnly) {
            keep = (depth == 1) && isCriticalCliField(propName, rawDesc, schema, false);
            cap = 44;
        } else {
            keep = (depth == 1) && isCriticalCliField(propName, rawDesc, schema, true);
            cap = 32;
        }
        if (keep) {
            const QString hint = cliMicroHint(propName, rawDesc, cap);
            if (!hint.isEmpty()) {
                out.insert(QStringLiteral("description"), hint);
            }
        }
    }
    if (schema.value(QStringLiteral("items")).isObject()) {
        out.insert(QStringLiteral("items"),
                   compactSchemaForCli(schema.value(QStringLiteral("items")).toObject(),
                                       depth + 1,
                                       mode,
                                       propName));
    }
    if (schema.value(QStringLiteral("anyOf")).isArray()) {
        QJsonArray branches;
        for (const QJsonValue &br : schema.value(QStringLiteral("anyOf")).toArray()) {
            branches.append(br.isObject()
                ? QJsonValue(compactSchemaForCli(br.toObject(), depth + 1, mode, propName))
                : br);
        }
        out.insert(QStringLiteral("anyOf"), branches);
    }
    if (schema.value(QStringLiteral("properties")).isObject()) {
        const QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
        QJsonObject compactProps;
        for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
            if (it.value().isObject()) {
                compactProps.insert(it.key(), compactSchemaForCli(it.value().toObject(), depth + 1, mode, it.key()));
            } else {
                compactProps.insert(it.key(), it.value());
            }
        }
        out.insert(QStringLiteral("properties"), compactProps);
    }
    return out;
}

QString compactToolSchemaLine(const QJsonObject &toolObj)
{
    const QJsonObject fn = toolObj.value(QStringLiteral("function")).toObject();
    const QString name = fn.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) return QString();
    QString desc = fn.value(QStringLiteral("description")).toString().simplified();
    if (desc.size() > 160) {
        desc = desc.left(157) + QStringLiteral("...");
    }
    const QJsonObject rawParams = fn.value(QStringLiteral("parameters")).toObject();
    QByteArray paramsJson = QJsonDocument(compactSchemaForCli(rawParams, 0, CliSchemaDescMode::ShortAll)).toJson(QJsonDocument::Compact);
    if (paramsJson.size() > 550) {
        paramsJson = QJsonDocument(compactSchemaForCli(rawParams, 0, CliSchemaDescMode::CriticalOnly)).toJson(QJsonDocument::Compact);
    }
    if (paramsJson.size() > 1300) {
        paramsJson = QJsonDocument(compactSchemaForCli(rawParams, 0, CliSchemaDescMode::Minimal)).toJson(QJsonDocument::Compact);
    }
    return QStringLiteral("- %1: %2\n  params: %3").arg(name, desc, QString::fromUtf8(paramsJson));
}

const QString kVisionDirPrefix = QStringLiteral("aicore_cli_vision_");

/// Removes a vision directory without recursion: only files this module writes are touched.
bool removeVisionDir(const QString &path)
{
    QDir dir(path);
    if (!dir.exists()) return true;
    const QStringList files = dir.entryList({QStringLiteral("vision_turn_*")}, QDir::Files | QDir::NoSymLinks);
    for (const QString &name : files) dir.remove(name);
    return QDir().rmdir(path);
}

/// Drops the directory now; on Windows a dying CLI may still hold a file, so retry a few times later.
void releaseVisionDir(QTemporaryDir *dir)
{
    const QString path = dir->path();
    dir->setAutoRemove(false);
    delete dir;
    if (removeVisionDir(path) || !QCoreApplication::instance()) return;
    for (const int delayMs : {300, 2000, 10000}) {
        QTimer::singleShot(delayMs, QCoreApplication::instance(), [path]() { removeVisionDir(path); });
    }
}

/// Directories left by a crashed process are at least a day old by the time they are collected.
void purgeStaleVisionDirs()
{
    const QDateTime limit = QDateTime::currentDateTime().addDays(-1);
    const QFileInfoList stale = QDir(QDir::tempPath()).entryInfoList(
        {kVisionDirPrefix + QLatin1Char('*')}, QDir::Dirs | QDir::NoSymLinks | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : stale) {
        if (fi.lastModified() < limit) removeVisionDir(fi.absoluteFilePath());
    }
}

/// Writes one data URL as PNG. Formats Qt cannot decode keep their own extension, the CLI reads them natively.
QString writeVisionImage(const QString &url, const QString &basePath)
{
    static const QRegularExpression headRe(
        QStringLiteral("^data:image/(png|jpeg|jpg|webp|gif)(?:;[^,;]+)*;base64,"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = headRe.match(url.left(200));
    if (!m.hasMatch()) return QString();
    const auto decoded = QByteArray::fromBase64Encoding(url.mid(m.capturedEnd()).simplified().remove(QLatin1Char(' ')).toLatin1(),
                                                        QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded || (*decoded).isEmpty()) return QString();
    const QByteArray &bytes = *decoded;

    QString path = basePath + QStringLiteral(".png");
    if (!bytes.startsWith("\x89PNG\r\n\x1a\n")) {
        const QImage img = QImage::fromData(bytes);
        if (!img.isNull()) {
            if (!img.save(path, "PNG")) return QString();
            QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            return path;
        }
        if (bytes.startsWith("\xFF\xD8\xFF")) path = basePath + QStringLiteral(".jpg");
        else if (bytes.startsWith("RIFF") && bytes.mid(8, 4) == "WEBP") path = basePath + QStringLiteral(".webp");
        else return QString();
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return QString();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (f.write(bytes) != bytes.size()) return QString();
    return path;
}

/// End (exclusive) of the JSON object that starts at `pos`, or -1 when it is not closed.
int jsonObjectEnd(const QString &text, int pos, int *openDepthOut = nullptr, bool *inStringOut = nullptr)
{
    int depth = 0;
    bool inString = false;
    bool escape = false;
    for (int i = pos; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (inString) {
            if (escape) escape = false;
            else if (c == QLatin1Char('\\')) escape = true;
            else if (c == QLatin1Char('"')) inString = false;
            continue;
        }
        if (c == QLatin1Char('"')) inString = true;
        else if (c == QLatin1Char('{')) ++depth;
        else if (c == QLatin1Char('}') && --depth == 0) return i + 1;
    }
    if (openDepthOut) *openDepthOut = depth;
    if (inStringOut) *inStringOut = inString;
    return -1;
}

/// Fixes the typical defects of JSON written by a model by hand.
QString repairJsonText(const QString &text)
{
    QString out;
    out.reserve(text.size() + 32);
    bool inString = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (!inString) {
            if (c == QLatin1Char(',')) {
                int j = i + 1;
                while (j < text.size() && text.at(j).isSpace()) ++j;
                if (j < text.size() && (text.at(j) == QLatin1Char('}') || text.at(j) == QLatin1Char(']'))) continue;
            }
            inString = c == QLatin1Char('"');
            out.append(c);
            continue;
        }
        if (c == QLatin1Char('\\')) {
            const QChar next = i + 1 < text.size() ? text.at(i + 1) : QChar();
            bool valid = !next.isNull() && QStringLiteral("\"\\/bfnrt").contains(next);
            if (next == QLatin1Char('u')) {
                static const QRegularExpression hexRe(QStringLiteral("^[0-9A-Fa-f]{4}$"));
                valid = hexRe.match(text.mid(i + 2, 4)).hasMatch();
            }
            out.append(c);
            if (valid) {
                out.append(next);
                ++i;
            } else {
                out.append(QLatin1Char('\\')); // "D:\Docs" written with a single backslash
            }
            continue;
        }
        if (c == QLatin1Char('\n')) out.append(QStringLiteral("\\n"));
        else if (c == QLatin1Char('\r')) out.append(QStringLiteral("\\r"));
        else if (c == QLatin1Char('\t')) out.append(QStringLiteral("\\t"));
        else if (c.unicode() < 0x20) out.append(QStringLiteral("\\u%1").arg(int(c.unicode()), 4, 16, QLatin1Char('0')));
        else {
            if (c == QLatin1Char('"')) inString = false;
            out.append(c);
        }
    }
    return out;
}

/// Text of a message; every image part becomes a marker. `imagePaths` holds one entry per image part.
QString extractMessageTextSanitized(const QJsonValue &contentVal, const QStringList &imagePaths = {})
{
    if (contentVal.isString()) {
        return contentVal.toString();
    }
    if (!contentVal.isArray()) {
        return QString();
    }
    QStringList parts;
    int imageIdx = 0;
    for (const QJsonValue &v : contentVal.toArray()) {
        const QJsonObject part = v.toObject();
        const QString ptype = part.value(QStringLiteral("type")).toString();
        if (ptype == QLatin1String("text") || ptype == QLatin1String("input_text")) {
            const QString t = part.value(QStringLiteral("text")).toString();
            if (!t.isEmpty()) parts.append(t);
        } else if (ptype == QLatin1String("image_url")) {
            const QString path = imagePaths.value(imageIdx++);
            parts.append(path.isEmpty()
                ? QStringLiteral("[Изображение опущено при передаче через текстовый CLI-мост]")
                : QStringLiteral("[Изображение: %1]").arg(QFileInfo(path).fileName()));
        }
    }
    return parts.join(QLatin1Char('\n'));
}

/// Tells the model where the images are. Codex receives them through --image, Claude opens them with its Read
/// tool, Antigravity CLI expands @path references.
QString visionPromptSection(const AiCliSubscriptionBackend::VisionFiles &vision)
{
    if (vision.isEmpty()) return QString();
    QStringList lines;
    QString intro;
    switch (vision.provider) {
    case AiProviderType::CodexCli:
        intro = QStringLiteral("К запросу приложены изображения в таком порядке. Рассмотри их перед ответом:");
        for (const QString &p : vision.paths) lines << QStringLiteral("- %1").arg(QFileInfo(p).fileName());
        break;
    case AiProviderType::AntigravityCli:
        intro = QStringLiteral("Рассмотри приложенные изображения перед ответом:");
        for (const QString &p : vision.paths) {
            QString escaped = QDir::fromNativeSeparators(p);
            escaped.replace(QLatin1Char(' '), QStringLiteral("\\ "));
            lines << QStringLiteral("- %1: @%2").arg(QFileInfo(p).fileName(), escaped);
        }
        break;
    default:
        intro = QStringLiteral(
            "Перед ответом открой каждый файл встроенным инструментом Read. Это единственное исключение из запрета "
            "на встроенные инструменты, другие файлы через Read не читай:");
        for (const QString &p : vision.paths) lines << QStringLiteral("- %1").arg(QDir::toNativeSeparators(p));
        break;
    }
    return QStringLiteral("### ИЗОБРАЖЕНИЯ ТЕКУЩЕГО ХОДА ###\n%1\n%2").arg(intro, lines.join(QLatin1Char('\n')));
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

QString readCodexConfigTomlModel(const QString &tomlPath)
{
    QFile f(tomlPath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString();
    }
    const QString text = QString::fromUtf8(f.readAll());
    static const QRegularExpression modelLineRe(
        QStringLiteral("^\\s*model\\s*=\\s*[\"']([^\"']+)[\"']"));
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString trimmed = rawLine.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#'))) {
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('['))) {
            // Stop before first TOML table section so nested provider tables are not mistaken for default model
            break;
        }
        const QRegularExpressionMatch m = modelLineRe.match(trimmed);
        if (m.hasMatch()) {
            return m.captured(1).trimmed();
        }
    }
    return QString();
}

bool isValidCliModelId(const QString &id)
{
    const QString s = id.trimmed();
    if (s.size() < 2 || s.size() > 120) {
        return false;
    }
    static const QRegularExpression idRe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._:/\\-\\[\\]]*$"));
    if (!idRe.match(s).hasMatch()) {
        return false;
    }
    const QString low = s.toLower();
    if (low == QLatin1String("auto") ||
        low == QLatin1String("default") ||
        low == QLatin1String("true") ||
        low == QLatin1String("false") ||
        low == QLatin1String("null") ||
        low == QLatin1String("none") ||
        low == QLatin1String("undefined")) {
        return false;
    }
    return true;
}

int defaultContextForCliModel(AiProviderType type, const QString &modelId, int explicitCtx)
{
    if (explicitCtx >= 4096) {
        return explicitCtx;
    }
    if (type == AiProviderType::AntigravityCli) {
        const QString idTrim = modelId.trimmed();
        if (idTrim.isEmpty() ||
            idTrim.contains(QLatin1String("gemini"), Qt::CaseInsensitive) ||
            idTrim.contains(QLatin1String("[1m]"), Qt::CaseInsensitive) ||
            idTrim.endsWith(QLatin1String("-1m"), Qt::CaseInsensitive)) {
            return 1000000;
        }
        if (idTrim.contains(QLatin1String("gpt-5"), Qt::CaseInsensitive) ||
            idTrim.contains(QLatin1String("codex"), Qt::CaseInsensitive)) {
            return 272000;
        }
        return 200000;
    }
    if (type == AiProviderType::ClaudeCli) {
        if (modelId.contains(QLatin1String("[1m]"), Qt::CaseInsensitive) ||
            modelId.endsWith(QLatin1String("-1m"), Qt::CaseInsensitive)) {
            return 1000000;
        }
        return 200000;
    }
    if (type == AiProviderType::CodexCli) {
        if (modelId.compare(QLatin1String("gpt-6.2-sol"), Qt::CaseInsensitive) == 0) return 500000;
        if (modelId.compare(QLatin1String("o4-mini"), Qt::CaseInsensitive) == 0) return 200000;
        return 272000;
    }
    return 200000;
}

bool appendUniqueCliModel(QList<AiModelInfo> &list,
                          QSet<QString> &seenLower,
                          const QString &rawId,
                          AiProviderType type,
                          int explicitCtx = 0)
{
    QString id = rawId.trimmed();
    if (type == AiProviderType::AntigravityCli &&
        id.startsWith(QLatin1String("models/"), Qt::CaseInsensitive)) {
        id = id.mid(7).trimmed();
    }
    if (!isValidCliModelId(id)) {
        return false;
    }
    const QString key = id.toLower();
    if (seenLower.contains(key)) {
        return false;
    }
    seenLower.insert(key);
    list.append(AiModelInfo{id, AiLlmClient::guessModelSupportsVision(id, type), defaultContextForCliModel(type, id, explicitCtx)});
    return true;
}

void extractModelsFromJsonArray(const QJsonArray &arr,
                                AiProviderType type,
                                QList<AiModelInfo> &out,
                                QSet<QString> &seenLower)
{
    for (const QJsonValue &v : arr) {
        if (v.isString()) {
            appendUniqueCliModel(out, seenLower, v.toString(), type);
            continue;
        }
        if (!v.isObject()) {
            continue;
        }
        const QJsonObject obj = v.toObject();
        const QString vis = obj.value(QStringLiteral("visibility")).toString().trimmed().toLower();
        if (vis == QLatin1String("hide") || obj.value(QStringLiteral("hidden")).toBool(false)) {
            continue;
        }
        QString id = obj.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty()) id = obj.value(QStringLiteral("slug")).toString().trimmed();
        if (id.isEmpty()) id = obj.value(QStringLiteral("name")).toString().trimmed();
        if (id.isEmpty()) id = obj.value(QStringLiteral("model")).toString().trimmed();
        if (id.isEmpty()) id = obj.value(QStringLiteral("modelId")).toString().trimmed();
        if (id.isEmpty()) id = obj.value(QStringLiteral("model_id")).toString().trimmed();

        int ctx = obj.value(QStringLiteral("context_window")).toInt(0);
        if (ctx < 4096) ctx = obj.value(QStringLiteral("contextWindow")).toInt(0);
        if (ctx < 4096) ctx = obj.value(QStringLiteral("context_length")).toInt(0);
        if (ctx < 4096) ctx = obj.value(QStringLiteral("inputTokenLimit")).toInt(0);
        if (ctx < 4096) ctx = obj.value(QStringLiteral("input_token_limit")).toInt(0);

        appendUniqueCliModel(out, seenLower, id, type, ctx);
    }
}

void extractModelsFromJsonObject(const QJsonObject &obj,
                                 AiProviderType type,
                                 QList<AiModelInfo> &out,
                                 QSet<QString> &seenLower)
{
    static const QStringList arrayKeys{
        QStringLiteral("models"),
        QStringLiteral("availableModels"),
        QStringLiteral("available_models"),
        QStringLiteral("modelCache"),
        QStringLiteral("cachedModels")
    };
    for (const QString &ak : arrayKeys) {
        const QJsonValue av = obj.value(ak);
        if (av.isArray()) {
            extractModelsFromJsonArray(av.toArray(), type, out, seenLower);
        }
    }

    static const QStringList directModelKeys{
        QStringLiteral("model"),
        QStringLiteral("lastModel"),
        QStringLiteral("selectedModel"),
        QStringLiteral("defaultModel")
    };
    for (const QString &dk : directModelKeys) {
        const QJsonValue dv = obj.value(dk);
        if (dv.isString()) {
            appendUniqueCliModel(out, seenLower, dv.toString(), type);
        }
    }

    // Antigravity CLI / JSON settings.json may store "model" as an object { name, availableModels, aliases }
    const QJsonValue modelVal = obj.value(QStringLiteral("model"));
    if (modelVal.isObject()) {
        const QJsonObject mo = modelVal.toObject();
        if (mo.value(QStringLiteral("name")).isString()) {
            appendUniqueCliModel(out, seenLower, mo.value(QStringLiteral("name")).toString(), type);
        }
        if (mo.value(QStringLiteral("default")).isString()) {
            appendUniqueCliModel(out, seenLower, mo.value(QStringLiteral("default")).toString(), type);
        }
        for (const QString &ak : arrayKeys) {
            const QJsonValue mav = mo.value(ak);
            if (mav.isArray()) {
                extractModelsFromJsonArray(mav.toArray(), type, out, seenLower);
            }
        }
        const QJsonObject aliases = mo.value(QStringLiteral("aliases")).toObject();
        for (auto it = aliases.constBegin(); it != aliases.constEnd(); ++it) {
            if (it.value().isString()) {
                appendUniqueCliModel(out, seenLower, it.value().toString(), type);
            } else if (it.value().isObject()) {
                const QJsonObject ao = it.value().toObject();
                const QString aModel = ao.value(QStringLiteral("model")).toString(
                    ao.value(QStringLiteral("name")).toString());
                appendUniqueCliModel(out, seenLower, aModel, type);
            }
        }
    }

    // stats-cache.json / state files: "modelUsage": { "claude-sonnet-4-5-...": { ... } }
    const QJsonObject usageObj = obj.value(QStringLiteral("modelUsage")).toObject();
    for (auto it = usageObj.constBegin(); it != usageObj.constEnd(); ++it) {
        appendUniqueCliModel(out, seenLower, it.key(), type);
    }

    if (type == AiProviderType::ClaudeCli) {
        const QJsonObject envObj = obj.value(QStringLiteral("env")).toObject();
        static const QStringList envModelKeys{
            QStringLiteral("ANTHROPIC_MODEL"),
            QStringLiteral("ANTHROPIC_DEFAULT_SONNET_MODEL"),
            QStringLiteral("ANTHROPIC_DEFAULT_OPUS_MODEL"),
            QStringLiteral("ANTHROPIC_DEFAULT_HAIKU_MODEL"),
            QStringLiteral("CLAUDE_CODE_SUBAGENT_MODEL")
        };
        for (const QString &ek : envModelKeys) {
            const QJsonValue ev = envObj.value(ek);
            if (ev.isString()) {
                appendUniqueCliModel(out, seenLower, ev.toString(), type);
            }
        }
    }
}

void scanJsonConfigFilesForModels(const QStringList &candidateFiles,
                                  AiProviderType type,
                                  QList<AiModelInfo> &out,
                                  QSet<QString> &seenLower,
                                  QStringList *sourcePathsOut)
{
    QSet<QString> scannedFiles;
    for (const QString &rawPath : candidateFiles) {
        const QFileInfo fi(rawPath);
        if (!fi.exists() || !fi.isFile()) {
            continue;
        }
        const QString cleanPath = QDir::cleanPath(fi.absoluteFilePath());
        if (scannedFiles.contains(cleanPath)) {
            continue;
        }
        scannedFiles.insert(cleanPath);

        QFile f(cleanPath);
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
        if (perr.error != QJsonParseError::NoError) {
            continue;
        }
        const int beforeCount = out.size();
        if (doc.isObject()) {
            extractModelsFromJsonObject(doc.object(), type, out, seenLower);
        } else if (doc.isArray()) {
            extractModelsFromJsonArray(doc.array(), type, out, seenLower);
        }
        if (out.size() > beforeCount && sourcePathsOut && !sourcePathsOut->contains(cleanPath)) {
            sourcePathsOut->append(cleanPath);
        }
    }
}

QString psSingleQuote(QString s)
{
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + s + QLatin1Char('\'');
}

#ifndef Q_OS_WIN
QString shSingleQuote(QString s)
{
    s.replace(QLatin1Char('\''), QStringLiteral("'\"'\"'"));
    return QLatin1Char('\'') + s + QLatin1Char('\'');
}
#endif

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
           type == AiProviderType::AntigravityCli;
}

QString AiCliSubscriptionBackend::executableBaseName(AiProviderType type)
{
    switch (type) {
    case AiProviderType::ClaudeCli: return QStringLiteral("claude");
    case AiProviderType::CodexCli:  return QStringLiteral("codex");
    case AiProviderType::AntigravityCli: return QStringLiteral("agy");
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

    const QStringList baseCandidates = QStringList{base};

    for (const QString &candBase : baseCandidates) {
        const QStringList candidates = {
            candBase,
            candBase + QStringLiteral(".exe"),
            candBase + QStringLiteral(".cmd"),
            candBase + QStringLiteral(".bat")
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
            searchDirs << QDir(localAppData).filePath(QStringLiteral("agy/bin"));
            searchDirs << QDir(localAppData).filePath(QStringLiteral("Programs/%1").arg(candBase));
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
            const QString found = QStandardPaths::findExecutable(candBase, QStringList{dir});
            if (!found.isEmpty()) {
                return found;
            }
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
    case AiProviderType::AntigravityCli:
        return QStringLiteral(
            "Установите Google Antigravity CLI (agy): https://antigravity.google/docs/getting-started\n"
            "Затем выполните вход через Google-аккаунт в терминале: agy login");
    default:
        return QString();
    }
}

QString AiCliSubscriptionBackend::loginCommandHint(AiProviderType type)
{
    switch (type) {
    case AiProviderType::ClaudeCli: return QStringLiteral("claude login");
    case AiProviderType::CodexCli:  return QStringLiteral("codex login");
    case AiProviderType::AntigravityCli: return QStringLiteral("agy login");
    default:                        return QString();
    }
}

QByteArray AiCliSubscriptionBackend::formatStdinPayload(AiProviderType type, const QString &prompt)
{
    if (type == AiProviderType::AntigravityCli) {
        const QJsonObject frame{
            {QStringLiteral("event"), QStringLiteral("user")},
            {QStringLiteral("message"), QJsonObject{
                {QStringLiteral("content"), prompt}
            }}
        };
        return QJsonDocument(frame).toJson(QJsonDocument::Compact) + "\n";
    }
    return prompt.toUtf8();
}

QList<AiModelInfo> AiCliSubscriptionBackend::parseAntigravityModelsOutput(const QString &stdoutText)
{
    QList<AiModelInfo> out;
    QSet<QString> seenLower;
    const QStringList lines = stdoutText.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1String("Fetching"), Qt::CaseInsensitive)) {
            continue;
        }
        const int tabPos = line.indexOf(QLatin1Char('\t'));
        if (tabPos <= 0) {
            continue;
        }
        const QString slug = line.left(tabPos).trimmed();
        appendUniqueCliModel(out, seenLower, slug, AiProviderType::AntigravityCli);
    }
    return out;
}

QList<AiModelInfo> AiCliSubscriptionBackend::loadCodexModelsCache(const QString &overrideCachePath,
                                                                    QStringList *sourcePathsOut)
{
    if (sourcePathsOut) sourcePathsOut->clear();
    QStringList candidatePaths;
    const QString over = overrideCachePath.trimmed();
    if (!over.isEmpty()) {
        const QFileInfo ofi(over);
        candidatePaths << (ofi.isDir()
                               ? QDir(ofi.absoluteFilePath()).filePath(QStringLiteral("models_cache.json"))
                               : over);
    } else {
        const QString codexHome = qEnvironmentVariable("CODEX_HOME").trimmed();
        if (!codexHome.isEmpty()) {
            candidatePaths << QDir(codexHome).filePath(QStringLiteral("models_cache.json"));
        }
        candidatePaths << QDir(QDir::homePath()).filePath(QStringLiteral(".codex/models_cache.json"));
    }

    QFile cacheFile;
    for (const QString &p : candidatePaths) {
        if (QFileInfo::exists(p) && QFileInfo(p).isFile()) {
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
        QString slug = m.value(QStringLiteral("slug")).toString().trimmed();
        if (slug.isEmpty()) slug = m.value(QStringLiteral("id")).toString().trimmed();
        if (slug.isEmpty() || seen.contains(slug)) continue;
        seen.insert(slug);
        int ctx = m.value(QStringLiteral("context_window")).toInt(0);
        if (ctx < 4096) ctx = 272000;
        const AiModelInfo info{slug, AiLlmClient::guessModelSupportsVision(slug, AiProviderType::CodexCli), ctx};
        allModels.append(info);
        const QString vis = m.value(QStringLiteral("visibility")).toString().trimmed().toLower();
        if (vis != QLatin1String("hide")) {
            visibleModels.append(info);
        }
    }
    QList<AiModelInfo> result = !visibleModels.isEmpty() ? visibleModels : allModels;
    if (!result.isEmpty() && sourcePathsOut) {
        sourcePathsOut->append(QDir::cleanPath(QFileInfo(cacheFile).absoluteFilePath()));
    }
    return result;
}

QList<AiModelInfo> AiCliSubscriptionBackend::loadClaudeModelsCache(const QString &overrideConfigPath,
                                                                     QStringList *sourcePathsOut)
{
    if (sourcePathsOut) sourcePathsOut->clear();
    static const QStringList claudeNames{
        QStringLiteral("models_cache.json"),
        QStringLiteral("models.json"),
        QStringLiteral("settings.json"),
        QStringLiteral("settings.local.json"),
        QStringLiteral("config.json"),
        QStringLiteral("stats-cache.json"),
        QStringLiteral(".claude.json")
    };

    QStringList candidateFiles;
    const QString over = overrideConfigPath.trimmed();
    if (!over.isEmpty()) {
        const QFileInfo ofi(over);
        if (ofi.isDir()) {
            const QDir dir(ofi.absoluteFilePath());
            for (const QString &fn : claudeNames) {
                candidateFiles << dir.filePath(fn);
            }
        } else {
            candidateFiles << over;
        }
    } else {
        QStringList dirs;
        const QString envDir = qEnvironmentVariable("CLAUDE_CONFIG_DIR").trimmed();
        if (!envDir.isEmpty()) dirs << envDir;
        dirs << QDir(QDir::homePath()).filePath(QStringLiteral(".claude"));
        QSet<QString> seenDirs;
        for (const QString &d : dirs) {
            const QString cleanDir = QDir::cleanPath(d);
            if (seenDirs.contains(cleanDir)) continue;
            seenDirs.insert(cleanDir);
            for (const QString &fn : claudeNames) {
                candidateFiles << QDir(cleanDir).filePath(fn);
            }
        }
        candidateFiles << QDir(QDir::homePath()).filePath(QStringLiteral(".claude.json"));
    }

    QList<AiModelInfo> out;
    QSet<QString> seenLower;
    scanJsonConfigFilesForModels(candidateFiles, AiProviderType::ClaudeCli, out, seenLower, sourcePathsOut);

    if (over.isEmpty()) {
        const QString envAnthropic = qEnvironmentVariable("ANTHROPIC_MODEL").trimmed();
        if (appendUniqueCliModel(out, seenLower, envAnthropic, AiProviderType::ClaudeCli) && sourcePathsOut) {
            sourcePathsOut->append(QStringLiteral("env:ANTHROPIC_MODEL"));
        }
        const QString envClaude = qEnvironmentVariable("CLAUDE_MODEL").trimmed();
        if (appendUniqueCliModel(out, seenLower, envClaude, AiProviderType::ClaudeCli) && sourcePathsOut) {
            sourcePathsOut->append(QStringLiteral("env:CLAUDE_MODEL"));
        }
    }
    return out;
}

QList<AiModelInfo> AiCliSubscriptionBackend::loadAntigravityModelsCache(const QString &overrideConfigPath,
                                                                          QStringList *sourcePathsOut)
{
    if (sourcePathsOut) sourcePathsOut->clear();
    static const QStringList configNames{
        QStringLiteral("models_cache.json"),
        QStringLiteral("models.json"),
        QStringLiteral("settings.json"),
        QStringLiteral("config.json"),
        QStringLiteral("state.json"),
        QStringLiteral("cache.json")
    };

    QStringList candidateFiles;
    const QString over = overrideConfigPath.trimmed();
    if (!over.isEmpty()) {
        const QFileInfo ofi(over);
        if (ofi.isDir()) {
            const QDir dir(ofi.absoluteFilePath());
            for (const QString &fn : configNames) {
                candidateFiles << dir.filePath(fn);
            }
        } else {
            candidateFiles << over;
        }
    } else {
        QStringList dirs;
        const QString envCfgDir = qEnvironmentVariable("ANTIGRAVITY_CONFIG_DIR").trimmed();
        if (!envCfgDir.isEmpty()) dirs << envCfgDir;
        dirs << QDir(QDir::homePath()).filePath(QStringLiteral(".gemini/antigravity-cli"));
        QSet<QString> seenDirs;
        for (const QString &d : dirs) {
            const QString cleanDir = QDir::cleanPath(d);
            if (seenDirs.contains(cleanDir)) continue;
            seenDirs.insert(cleanDir);
            for (const QString &fn : configNames) {
                candidateFiles << QDir(cleanDir).filePath(fn);
            }
        }
    }

    QList<AiModelInfo> out;
    QSet<QString> seenLower;
    scanJsonConfigFilesForModels(candidateFiles, AiProviderType::AntigravityCli, out, seenLower, sourcePathsOut);

    if (over.isEmpty()) {
        const QString envModel = qEnvironmentVariable("ANTIGRAVITY_MODEL").trimmed();
        if (appendUniqueCliModel(out, seenLower, envModel, AiProviderType::AntigravityCli) && sourcePathsOut) {
            sourcePathsOut->append(QStringLiteral("env:ANTIGRAVITY_MODEL"));
        }
    }
    return out;
}

AiCliSubscriptionBackend::CliModelDiscoveryResult AiCliSubscriptionBackend::discoverModels(
    AiProviderType type,
    const QString &overrideConfigPath)
{
    CliModelDiscoveryResult res;
    QSet<QString> seenLower;
    seenLower.insert(QStringLiteral("auto"));

    switch (type) {
    case AiProviderType::ClaudeCli: {
        res.models.append(AiModelInfo{QStringLiteral("auto"), true, 200000});
        const QList<AiModelInfo> live = loadClaudeModelsCache(overrideConfigPath, &res.sourcePaths);
        for (const auto &mi : live) {
            const QString key = mi.id.trimmed().toLower();
            if (mi.id.isEmpty() || seenLower.contains(key)) continue;
            seenLower.insert(key);
            res.models.append(mi);
            res.discoveredCount++;
        }
        static const QList<AiModelInfo> curatedClaude{
            {QStringLiteral("sonnet"), false, 200000},
            {QStringLiteral("opus"), false, 200000},
            {QStringLiteral("haiku"), false, 200000},
            {QStringLiteral("claude-sonnet-4-5"), false, 200000},
            {QStringLiteral("claude-opus-4-5"), false, 200000},
            {QStringLiteral("claude-haiku-4-5"), false, 200000}
        };
        for (const auto &mi : curatedClaude) {
            const QString key = mi.id.toLower();
            if (!seenLower.contains(key)) {
                seenLower.insert(key);
                res.models.append(mi);
            }
        }
        break;
    }
    case AiProviderType::CodexCli: {
        res.models.append(AiModelInfo{QStringLiteral("auto"), true, 272000});
        const QList<AiModelInfo> cached = loadCodexModelsCache(overrideConfigPath, &res.sourcePaths);
        for (const auto &mi : cached) {
            const QString key = mi.id.trimmed().toLower();
            if (mi.id.isEmpty() || seenLower.contains(key)) continue;
            seenLower.insert(key);
            res.models.append(mi);
            res.discoveredCount++;
        }

        QStringList tomlCandidates;
        const QString over = overrideConfigPath.trimmed();
        if (!over.isEmpty()) {
            const QFileInfo ofi(over);
            if (ofi.isDir()) {
                tomlCandidates << QDir(ofi.absoluteFilePath()).filePath(QStringLiteral("config.toml"));
            }
        } else {
            const QString codexHome = qEnvironmentVariable("CODEX_HOME").trimmed();
            if (!codexHome.isEmpty()) {
                tomlCandidates << QDir(codexHome).filePath(QStringLiteral("config.toml"));
            }
            tomlCandidates << QDir(QDir::homePath()).filePath(QStringLiteral(".codex/config.toml"));
        }
        for (const QString &tomlPath : tomlCandidates) {
            const QString tomlModel = readCodexConfigTomlModel(tomlPath);
            if (appendUniqueCliModel(res.models, seenLower, tomlModel, AiProviderType::CodexCli)) {
                res.discoveredCount++;
                const QString cleanToml = QDir::cleanPath(QFileInfo(tomlPath).absoluteFilePath());
                if (!res.sourcePaths.contains(cleanToml)) {
                    res.sourcePaths.append(cleanToml);
                }
            }
        }

        if (cached.isEmpty()) {
            static const QList<AiModelInfo> curatedCodex{
                {QStringLiteral("gpt-6.3-astra"), false, 272000},
                {QStringLiteral("gpt-6.2-sol"), false, 500000},
                {QStringLiteral("gpt-5.3-codex"), false, 272000},
                {QStringLiteral("o4-mini"), false, 200000}
            };
            for (const auto &mi : curatedCodex) {
                const QString key = mi.id.toLower();
                if (!seenLower.contains(key)) {
                    seenLower.insert(key);
                    res.models.append(mi);
                }
            }
        }
        break;
    }
    case AiProviderType::AntigravityCli: {
        res.models.append(AiModelInfo{QStringLiteral("auto"), true, 1000000});
        const QList<AiModelInfo> live = loadAntigravityModelsCache(overrideConfigPath, &res.sourcePaths);
        for (const auto &mi : live) {
            const QString key = mi.id.trimmed().toLower();
            if (mi.id.isEmpty() || seenLower.contains(key)) continue;
            seenLower.insert(key);
            res.models.append(mi);
            res.discoveredCount++;
        }
        static const QList<AiModelInfo> curatedAntigravity{
            {QStringLiteral("gemini-4-neon-high"), true, 1000000},
            {QStringLiteral("gemini-4-neon-medium"), true, 1000000},
            {QStringLiteral("gemini-4-neon-low"), true, 1000000},
            {QStringLiteral("gemini-4-neon-xhigh"), true, 1000000},
            {QStringLiteral("gemini-helium-high"), true, 1000000},
            {QStringLiteral("gemini-helium-medium"), true, 1000000},
            {QStringLiteral("gemini-helium-low"), true, 1000000},
            {QStringLiteral("gemini-4-carbon-high"), true, 1000000},
            {QStringLiteral("gemini-4-carbon-medium"), true, 1000000},
            {QStringLiteral("gemini-4-hydrogen-high"), true, 1000000},
            {QStringLiteral("gemini-pro-orchestrator-neon"), true, 1000000},
            {QStringLiteral("gemini-pro-orchestrator"), true, 1000000},
            {QStringLiteral("claude-opus-5-5-high"), true, 200000},
            {QStringLiteral("claude-sonnet-5-5-high"), true, 200000}
        };
        for (const auto &mi : curatedAntigravity) {
            const QString key = mi.id.toLower();
            if (!seenLower.contains(key)) {
                seenLower.insert(key);
                res.models.append(mi);
            }
        }
        break;
    }
    default:
        break;
    }
    res.sourcePaths.removeDuplicates();
    return res;
}

QList<AiModelInfo> AiCliSubscriptionBackend::defaultModels(AiProviderType type)
{
    return discoverModels(type).models;
}

AiCliSubscriptionBackend::TerminalLoginSpec AiCliSubscriptionBackend::buildTerminalLoginSpec(
    AiProviderType type,
    const QString &customPath)
{
    TerminalLoginSpec spec;
    if (!isCliProvider(type)) {
        spec.error = QStringLiteral("Выбранный провайдер не использует CLI-подписку.");
        return spec;
    }

    const QString exe = resolveExecutable(type, customPath);
    const QString hintCmd = loginCommandHint(type);
    spec.cliFound = !exe.isEmpty();
    spec.displayCommand = hintCmd;

#ifdef Q_OS_WIN
    spec.program = QStringLiteral("powershell.exe");
    QString psScript;
    if (spec.cliFound) {
        const QString nativeExe = QDir::toNativeSeparators(exe);
        QString invokeLine = QStringLiteral("& ") + psSingleQuote(nativeExe);
        if (type == AiProviderType::ClaudeCli || type == AiProviderType::CodexCli || type == AiProviderType::AntigravityCli) {
            invokeLine += QStringLiteral(" login");
        }
        psScript = QStringLiteral("Write-Host ") +
                   psSingleQuote(QStringLiteral("AiEngineer: авторизация CLI (%1)...").arg(hintCmd)) +
                   QStringLiteral(" -ForegroundColor Cyan; ") + invokeLine;
    } else {
        const QString installNote = cliInstallHint(type).replace(QLatin1Char('\n'), QStringLiteral("; "));
        psScript = QStringLiteral("Write-Host ") +
                   psSingleQuote(QStringLiteral("CLI для команды '%1' не найден.").arg(hintCmd)) +
                   QStringLiteral(" -ForegroundColor Yellow; Write-Host ") +
                   psSingleQuote(installNote);
    }
    spec.arguments = QStringList{
        QStringLiteral("-NoLogo"),
        QStringLiteral("-NoExit"),
        QStringLiteral("-Command"),
        psScript
    };
    spec.ok = true;
#else
    QString shellBody;
    if (spec.cliFound) {
        QString runCmd = shSingleQuote(exe);
        if (type == AiProviderType::ClaudeCli || type == AiProviderType::CodexCli || type == AiProviderType::AntigravityCli) {
            runCmd += QStringLiteral(" login");
        }
        shellBody = QStringLiteral("printf '%s\\n' ") +
                    shSingleQuote(QStringLiteral("AiEngineer: авторизация CLI (%1)...").arg(hintCmd)) +
                    QStringLiteral("; ") + runCmd +
                    QStringLiteral("; echo; exec \"${SHELL:-/bin/sh}\"");
    } else {
        shellBody = QStringLiteral("printf '%s\\n' ") +
                    shSingleQuote(QStringLiteral("CLI не найден. %1").arg(cliInstallHint(type))) +
                    QStringLiteral("; echo; exec \"${SHELL:-/bin/sh}\"");
    }

    static const QStringList termCandidates{
        QStringLiteral("x-terminal-emulator"),
        QStringLiteral("gnome-terminal"),
        QStringLiteral("konsole"),
        QStringLiteral("xfce4-terminal"),
        QStringLiteral("xterm")
    };
    for (const QString &termName : termCandidates) {
        const QString termPath = QStandardPaths::findExecutable(termName);
        if (!termPath.isEmpty()) {
            spec.program = termPath;
            if (termName == QLatin1String("gnome-terminal")) {
                spec.arguments = QStringList{QStringLiteral("--"), QStringLiteral("/bin/sh"), QStringLiteral("-lc"), shellBody};
            } else {
                spec.arguments = QStringList{QStringLiteral("-e"), QStringLiteral("/bin/sh"), QStringLiteral("-lc"), shellBody};
            }
            spec.ok = true;
            break;
        }
    }
    if (!spec.ok) {
        spec.error = QStringLiteral("Не найден эмулятор терминала. Откройте терминал вручную и выполните: %1")
                         .arg(spec.displayCommand);
    }
#endif
    return spec;
}

bool AiCliSubscriptionBackend::launchTerminalLogin(AiProviderType type,
                                                   const QString &customPath,
                                                   QString *launchedCommandOut,
                                                   QString *errorOut)
{
    const TerminalLoginSpec spec = buildTerminalLoginSpec(type, customPath);
    if (launchedCommandOut) {
        *launchedCommandOut = spec.displayCommand;
    }
    if (!spec.ok) {
        if (errorOut) *errorOut = spec.error;
        return false;
    }

    QProcess proc;
    proc.setProgram(spec.program);
    proc.setArguments(spec.arguments);
#ifdef Q_OS_WIN
    proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
        args->flags = (args->flags & ~DWORD(CREATE_NO_WINDOW) & ~DWORD(DETACHED_PROCESS)) | DWORD(CREATE_NEW_CONSOLE);
        if (args->startupInfo) {
            args->startupInfo->dwFlags &= ~DWORD(STARTF_USESTDHANDLES);
        }
    });
#endif
    if (!proc.startDetached()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Не удалось запустить терминал (%1). Откройте терминал вручную и выполните: %2")
                            .arg(spec.program, spec.displayCommand);
        }
        return false;
    }
    return true;
}

QString AiCliVisionFiles::directory() const
{
    return dir ? dir->path() : QString();
}

AiCliSubscriptionBackend::VisionFiles AiCliSubscriptionBackend::materializeVisionImages(AiProviderType provider,
                                                                                        const QJsonArray &messages,
                                                                                        bool currentTurnOnly)
{
    struct Item {
        int message;
        int part; // ordinal of the image inside the message
        QString url;
    };
    VisionFiles out;
    out.provider = provider;
    QList<Item> items;
    const int first = currentTurnOnly ? qMax(0, AiLlmClient::turnStartIndex(messages)) : 0;
    for (int i = first; i < messages.size(); ++i) {
        int part = 0;
        for (const QJsonValue &v : messages.at(i).toObject().value(QStringLiteral("content")).toArray()) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("type")).toString() != QLatin1String("image_url")) continue;
            const QJsonValue img = o.value(QStringLiteral("image_url"));
            items.append(Item{i, part++, img.isString() ? img.toString()
                                                        : img.toObject().value(QStringLiteral("url")).toString()});
        }
        if (part > 0) out.pathsByMessage.insert(i, QStringList(part, QString()));
    }
    if (items.isEmpty()) return out;
    if (items.size() > kMaxVisionFiles) items.remove(0, items.size() - kMaxVisionFiles);

    purgeStaleVisionDirs();
    auto dir = std::shared_ptr<QTemporaryDir>(
        new QTemporaryDir(QDir(QDir::tempPath()).filePath(kVisionDirPrefix + QStringLiteral("XXXXXX"))), releaseVisionDir);
    if (!dir->isValid()) return out;
    QFile::setPermissions(dir->path(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    int turn = 0;
    int previousMessage = -1;
    for (const Item &item : items) {
        if (item.message != previousMessage) ++turn;
        previousMessage = item.message;
        const QString path = writeVisionImage(
            item.url, QDir(dir->path()).filePath(QStringLiteral("vision_turn_%1_%2").arg(turn).arg(item.part + 1)));
        if (path.isEmpty()) continue;
        out.pathsByMessage[item.message][item.part] = path;
        out.paths.append(path);
    }
    if (!out.paths.isEmpty()) out.dir = dir;
    return out;
}

bool AiCliSubscriptionBackend::parseLenientJsonObject(const QString &text, QJsonObject *out)
{
    QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
    if (!doc.isObject()) doc = QJsonDocument::fromJson(repairJsonText(text).toUtf8());
    if (!doc.isObject()) return false;
    if (out) *out = doc.object();
    return true;
}

QStringList AiCliSubscriptionBackend::buildArguments(const AiProviderProfile &profile,
                                                     bool isTest,
                                                     AiReasoningEffort reasoningEffort,
                                                     const QString &resumeSessionId,
                                                     bool persistentSession,
                                                     const VisionFiles &vision)
{
    QStringList args;
    QStringList imageArgs;
    const QString resumeId = resumeSessionId.trimmed();
    // Test pings are always isolated: never persist or resume a session for them.
    const bool resume = !isTest && !resumeId.isEmpty();
    // Legacy callers (no resume, no persistentSession flag) keep the old ephemeral behavior.
    const bool persist = !isTest && (resume || persistentSession);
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
             << QStringLiteral("--verbose");
        if (resume) {
            args << QStringLiteral("--resume") << resumeId;
        } else if (!persist) {
            args << QStringLiteral("--no-session-persistence");
        }
        if (vision.isEmpty()) {
            args << QStringLiteral("--tools") << QString();
        } else {
            // --add-dir takes a list, so another option has to follow it.
            args << QStringLiteral("--add-dir") << QDir::toNativeSeparators(vision.directory())
                 << QStringLiteral("--tools") << QStringLiteral("Read");
        }
        if (!model.isEmpty()) {
            args << QStringLiteral("--model") << model;
        }
        args.append(extra);
        break;
    case AiProviderType::CodexCli:
        // `exec --image` takes a list, so it must precede another option: otherwise it swallows the "-" prompt.
        for (const QString &p : vision.paths) {
            imageArgs << QStringLiteral("--image") << QDir::toNativeSeparators(p);
        }
        if (resume) {
            // `codex exec resume [OPTIONS] [SESSION_ID] [PROMPT]` does not accept --color or --sandbox.
            args << QStringLiteral("exec") << QStringLiteral("resume") << imageArgs
                 << QStringLiteral("--json")
                 << QStringLiteral("--skip-git-repo-check")
                 << QStringLiteral("--disable") << QStringLiteral("shell_tool")
                 << QStringLiteral("--disable") << QStringLiteral("apps")
                 << QStringLiteral("--disable") << QStringLiteral("browser_use")
                 << QStringLiteral("-c") << QStringLiteral("approval_policy=never");
        } else {
            args << QStringLiteral("exec") << imageArgs
                 << QStringLiteral("--json");
            if (!persist) {
                args << QStringLiteral("--ephemeral");
            }
            args << QStringLiteral("--color") << QStringLiteral("never")
                 << QStringLiteral("--skip-git-repo-check")
                 << QStringLiteral("--sandbox") << QStringLiteral("read-only")
                 << QStringLiteral("--disable") << QStringLiteral("shell_tool")
                 << QStringLiteral("--disable") << QStringLiteral("apps")
                 << QStringLiteral("--disable") << QStringLiteral("browser_use")
                 << QStringLiteral("-c") << QStringLiteral("approval_policy=never");
        }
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
        if (resume) {
            args << resumeId;
        }
        args << QStringLiteral("-");
        break;
    case AiProviderType::AntigravityCli:
        args << QStringLiteral("--input-format") << QStringLiteral("stream-json")
             << QStringLiteral("--output-format") << QStringLiteral("stream-json")
             << QStringLiteral("--disable-slash-commands");
        if (!vision.isEmpty()) {
            args << QStringLiteral("--add-dir") << QDir::toNativeSeparators(vision.directory());
        }
        if (resume) {
            args << QStringLiteral("--conversation") << resumeId;
        }
        if (reasoningEffort != AiReasoningEffort::Auto) {
            QString eff;
            switch (reasoningEffort) {
            case AiReasoningEffort::Off:    eff = QStringLiteral("none"); break;
            case AiReasoningEffort::Low:    eff = QStringLiteral("low"); break;
            case AiReasoningEffort::Medium: eff = QStringLiteral("medium"); break;
            case AiReasoningEffort::High:   eff = QStringLiteral("high"); break;
            default: break;
            }
            if (!eff.isEmpty()) {
                args << QStringLiteral("--effort") << eff;
            }
        }
        if (!model.isEmpty()) {
            args << QStringLiteral("--model") << model;
        }
        args.append(extra);
        break;
    default:
        break;
    }
    return args;
}

QHash<QString, QString> AiCliSubscriptionBackend::computeToolCatalogHashes(const QJsonArray &openAiTools)
{
    QHash<QString, QString> hashes;
    hashes.reserve(openAiTools.size());
    for (const QJsonValue &v : openAiTools) {
        const QJsonObject obj = v.toObject();
        QString name = obj.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) {
            name = obj.value(QStringLiteral("name")).toString().trimmed();
        }
        if (name.isEmpty()) continue;
        const QByteArray compact = QJsonDocument(obj).toJson(QJsonDocument::Compact);
        hashes.insert(name, QString::fromLatin1(QCryptographicHash::hash(compact, QCryptographicHash::Sha256).toHex()));
    }
    return hashes;
}

bool AiCliSubscriptionBackend::computeAddedToolsForResume(const QHash<QString, QString> &syncedToolHashes,
                                                          const QJsonArray &currentTools,
                                                          QJsonArray *addedToolsOut,
                                                          QHash<QString, QString> *updatedHashesOut)
{
    const QHash<QString, QString> currentHashes = computeToolCatalogHashes(currentTools);
    if (updatedHashesOut) {
        *updatedHashesOut = currentHashes;
    }
    if (addedToolsOut) {
        *addedToolsOut = QJsonArray();
    }
    for (auto it = syncedToolHashes.constBegin(); it != syncedToolHashes.constEnd(); ++it) {
        const auto curIt = currentHashes.constFind(it.key());
        if (curIt == currentHashes.constEnd() || curIt.value() != it.value()) {
            return false;
        }
    }
    if (addedToolsOut) {
        QJsonArray added;
        for (const QJsonValue &v : currentTools) {
            const QJsonObject obj = v.toObject();
            QString name = obj.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString().trimmed();
            if (name.isEmpty()) {
                name = obj.value(QStringLiteral("name")).toString().trimmed();
            }
            if (!name.isEmpty() && !syncedToolHashes.contains(name)) {
                added.append(v);
            }
        }
        *addedToolsOut = added;
    }
    return true;
}

QString AiCliSubscriptionBackend::buildDeltaPromptForCli(const QJsonArray &deltaMessages,
                                                         bool isTest,
                                                         const QJsonArray &addedTools,
                                                         const VisionFiles &vision)
{
    if (isTest) {
        return QStringLiteral("Ответь одним словом: OK");
    }

    QStringList historyParts;
    for (int i = 0; i < deltaMessages.size(); ++i) {
        const QJsonObject msg = deltaMessages.at(i).toObject();
        const QString role = msg.value(QStringLiteral("role")).toString().trimmed().toLower();
        const QString text = extractMessageTextSanitized(msg.value(QStringLiteral("content")),
                                                         vision.pathsByMessage.value(i));
        if (role == QLatin1String("system")) {
            // The resumed CLI session already owns the system instructions; never resend them.
            continue;
        }
        if (role == QLatin1String("user")) {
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

    QString prompt = QStringLiteral(
        "[ПРОДОЛЖЕНИЕ СЕССИИ] Системные инструкции и каталог инструментов уже загружены в этой сессии — "
        "не повторяю их. Ниже только новые сообщения и результаты инструментов, появившиеся после последнего шага.");
    if (!addedTools.isEmpty()) {
        QStringList addedToolLines;
        for (const QJsonValue &tv : addedTools) {
            const QString line = compactToolSchemaLine(tv.toObject());
            if (!line.isEmpty()) addedToolLines.append(line);
        }
        if (!addedToolLines.isEmpty()) {
            prompt += QStringLiteral(
                "\n\n### ДОБАВЛЕНЫ НОВЫЕ ИНСТРУМЕНТЫ AICORE ###\n"
                "К уже загруженному каталогу добавлены новые инструменты (вызывай их тем же тегом "
                "<tool_call>{\"name\":\"tool_name\",\"arguments\":{...}}</tool_call>):\n\n")
                + addedToolLines.join(QLatin1Char('\n'));
        }
    }
    if (!historyParts.isEmpty()) {
        prompt += QStringLiteral("\n\n### НОВЫЕ СООБЩЕНИЯ ###\n") + historyParts.join(QStringLiteral("\n\n"));
    }
    if (!vision.isEmpty()) prompt += QStringLiteral("\n\n") + visionPromptSection(vision);
    prompt += QStringLiteral("\n\nПродолжи выполнение с учётом состояния сессии.");
    return prompt;
}

AiTokenUsage AiCliSubscriptionBackend::normalizeTurnUsage(AiProviderType provider,
                                                          bool isResumedTurn,
                                                          const AiTokenUsage &rawUsage,
                                                          int &cumulativePromptTokensInOut,
                                                          int &cumulativeCachedTokensInOut,
                                                          int prevTurnPromptTokens,
                                                          int *cumulativeCompletionTokensInOut)
{
    if (provider == AiProviderType::AntigravityCli) {
        AiTokenUsage out = rawUsage;
        const int rawUncached = qMax(0, rawUsage.promptTokens);
        const int rawCached = qMax(0, rawUsage.cachedTokens);
        const int rawComp = qMax(0, rawUsage.completionTokens);
        const int prevUncached = cumulativePromptTokensInOut;
        const int prevCached = cumulativeCachedTokensInOut;
        const int prevComp = cumulativeCompletionTokensInOut ? *cumulativeCompletionTokensInOut : 0;
        const bool hasBaseline = (prevUncached > 0 || prevCached > 0 || prevComp > 0);
        const bool monotonic = (rawUncached >= prevUncached) &&
                               (rawCached >= prevCached) &&
                               (!cumulativeCompletionTokensInOut || rawComp >= prevComp);
        const bool increased = (rawUncached > prevUncached) ||
                               (rawCached > prevCached) ||
                               (cumulativeCompletionTokensInOut && rawComp > prevComp);

        if (isResumedTurn && hasBaseline && monotonic && increased) {
            const int deltaUncached = rawUncached - prevUncached;
            const int deltaCached = rawCached - prevCached;
            out.cachedTokens = deltaCached;
            out.promptTokens = deltaCached + deltaUncached;
            if (cumulativeCompletionTokensInOut) {
                out.completionTokens = rawComp - prevComp;
                *cumulativeCompletionTokensInOut = rawComp;
            }
            out.totalTokens = out.promptTokens + out.completionTokens;
            cumulativePromptTokensInOut = rawUncached;
            cumulativeCachedTokensInOut = rawCached;
            return out;
        }

        // First turn, non-cumulative replay, or counter reset: adopt raw counters as baseline.
        cumulativePromptTokensInOut = rawUncached;
        cumulativeCachedTokensInOut = rawCached;
        if (cumulativeCompletionTokensInOut) {
            *cumulativeCompletionTokensInOut = rawComp;
        }
        out.cachedTokens = rawCached;
        out.promptTokens = rawUncached + rawCached;
        out.completionTokens = rawComp;
        out.totalTokens = out.promptTokens + out.completionTokens;
        return out;
    }

    if (provider != AiProviderType::CodexCli) {
        return rawUsage;
    }

    AiTokenUsage out = rawUsage;
    if (!isResumedTurn) {
        cumulativePromptTokensInOut = rawUsage.promptTokens;
        cumulativeCachedTokensInOut = rawUsage.cachedTokens;
        return out;
    }

    if (cumulativePromptTokensInOut > 0 && rawUsage.promptTokens > cumulativePromptTokensInOut) {
        const int deltaPrompt = rawUsage.promptTokens - cumulativePromptTokensInOut;
        // Guard for future Codex CLI versions switching from cumulative to per-turn usage:
        // on an append-only resumed thread, current-turn input tokens cannot drop below half the previous turn.
        if (prevTurnPromptTokens <= 0 || deltaPrompt >= (prevTurnPromptTokens / 2)) {
            out.promptTokens = deltaPrompt;
            cumulativePromptTokensInOut = rawUsage.promptTokens;
            if (rawUsage.cachedTokens >= cumulativeCachedTokensInOut) {
                out.cachedTokens = rawUsage.cachedTokens - cumulativeCachedTokensInOut;
                cumulativeCachedTokensInOut = rawUsage.cachedTokens;
            }
            out.totalTokens = out.promptTokens + out.completionTokens;
            return out;
        }
    }

    // Non-cumulative or reset counter: adopt rawUsage directly as the new baseline.
    cumulativePromptTokensInOut = rawUsage.promptTokens;
    cumulativeCachedTokensInOut = rawUsage.cachedTokens;
    return out;
}

QString AiCliSubscriptionBackend::buildPromptForCli(const QJsonArray &openAiMessages,
                                                    const QJsonArray &openAiTools,
                                                    bool isTest,
                                                    const VisionFiles &vision)
{
    if (isTest) {
        return QStringLiteral("Ответь одним словом: OK");
    }

    QStringList sections;
    QStringList systemParts;
    QStringList historyParts;

    for (int i = 0; i < openAiMessages.size(); ++i) {
        const QJsonObject msg = openAiMessages.at(i).toObject();
        const QString role = msg.value(QStringLiteral("role")).toString().trimmed().toLower();
        const QString text = extractMessageTextSanitized(msg.value(QStringLiteral("content")),
                                                         vision.pathsByMessage.value(i));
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
        sections.append(QStringLiteral(
            "НЕ используй встроенные shell/file-инструменты самого CLI (если они доступны).\n") + textToolProtocol(openAiTools));
    }

    if (!historyParts.isEmpty()) {
        sections.append(QStringLiteral("### ДИАЛОГ ###\n%1").arg(historyParts.join(QStringLiteral("\n\n"))));
    }

    if (!vision.isEmpty()) sections.append(visionPromptSection(vision));

    sections.append(openAiTools.isEmpty()
        ? QStringLiteral("Сформируй следующий ответ ассистента.")
        : QStringLiteral(
              "Сформируй следующий ответ ассистента. "
              "ВАЖНО: если для выполнения запроса нужно создать/изменить/прочитать чертёж или документ, "
              "НЕ ограничивайся описанием намерения в тексте — обязательно выведи в ответе блок <tool_call>{\"name\":\"...\",\"arguments\":{...}}</tool_call>."));
    return sections.join(QStringLiteral("\n\n"));
}

QString AiCliSubscriptionBackend::textToolProtocol(const QJsonArray &openAiTools)
{
    QStringList toolLines;
    for (const QJsonValue &tv : openAiTools) {
        const QString line = compactToolSchemaLine(tv.toObject());
        if (!line.isEmpty()) toolLines.append(line);
    }
    return QStringLiteral(
        "### ДОСТУПНЫЕ ИНСТРУМЕНТЫ AICORE ###\n"
        "Для работы с проектом, файлами, чертежами, Word/Excel/PDF используй ТОЛЬКО перечисленные ниже инструменты AiCore.\n"
        "Чтобы вызвать инструмент, выведи строго блок вида:\n"
        "<tool_call>{\"name\":\"tool_name\",\"arguments\":{\"param\":\"value\"}}</tool_call>\n"
        "Можно вывести несколько блоков <tool_call>...</tool_call> подряд. "
        "После вывода <tool_call> НЕ придумывай результат и немедленно завершай ответ — система передаст результат на следующем шаге.\n\n")
        + toolLines.join(QLatin1Char('\n'));
}

int AiCliSubscriptionBackend::jsonObjectEnd(const QString &text, int pos)
{
    return ::jsonObjectEnd(text, pos);
}

QList<AiToolCall> AiCliSubscriptionBackend::extractToolCallsFromText(const QString &text, QString *cleanTextOut)
{
    static const QString kOpen = QStringLiteral("<tool_call>");
    static const QString kClose = QStringLiteral("</tool_call>");

    QList<AiToolCall> calls;
    // Unique in the whole conversation: a repeated id would pair a call with the result of an older one.
    auto nextId = []() { return QStringLiteral("cli_call_") + QUuid::createUuid().toString(QUuid::Id128).left(12); };
    auto appendCall = [&](const QJsonObject &obj) {
        AiToolCall tc;
        tc.id = nextId();
        tc.name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (tc.name.isEmpty()) return false;
        QJsonValue args;
        for (const char *key : {"arguments", "parameters", "input"}) {
            args = obj.value(QLatin1String(key));
            if (!args.isUndefined()) break;
        }
        if (args.isObject()) {
            tc.arguments = args.toObject();
        } else if (args.isString()) {
            if (!parseLenientJsonObject(args.toString(), &tc.arguments) && !args.toString().trimmed().isEmpty()) {
                tc.argumentsParseFailed = true;
                tc.rawArgumentsSnippet = args.toString().left(400);
            }
        } else if (!args.isUndefined() && !args.isNull()) {
            tc.argumentsParseFailed = true;
            tc.rawArgumentsSnippet = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)).left(400);
        }
        calls.append(tc);
        return true;
    };
    // A payload that cannot be read is still reported as a failed call, so that the runner asks for a correction.
    auto appendBroken = [&](const QString &inner) {
        static const QRegularExpression nameRe(QStringLiteral("\"name\"\\s*:\\s*\"([^\"]+)\""));
        const QRegularExpressionMatch nm = nameRe.match(inner);
        AiToolCall bad;
        bad.id = nextId();
        bad.name = nm.hasMatch() ? nm.captured(1).trimmed() : QStringLiteral("invalid_tool_call");
        bad.argumentsParseFailed = true;
        bad.rawArgumentsSnippet = inner.left(400);
        calls.append(bad);
    };
    auto parseCall = [](const QString &inner, QJsonObject *obj) {
        return parseLenientJsonObject(inner, obj) && !obj->value(QStringLiteral("name")).toString().trimmed().isEmpty();
    };
    // The model may forget the last brace; a string or a nested object cut in the middle is not completed.
    auto parseUnclosed = [&](QString inner, QJsonObject *obj) {
        inner = inner.trimmed();
        int depth = 0;
        bool inString = false;
        if (::jsonObjectEnd(inner, 0, &depth, &inString) >= 0 || depth != 1 || inString || !inner.endsWith(QLatin1Char('}'))) {
            return false;
        }
        return parseCall(inner + QLatin1Char('}'), obj);
    };

    // 1. <tool_call> tags.
    QString clean;
    int pos = 0;
    while (pos < text.size()) {
        const int open = text.indexOf(kOpen, pos, Qt::CaseInsensitive);
        if (open < 0) break;
        static const QRegularExpression leadRe(QStringLiteral("\\G\\s*(?:```[A-Za-z_]*\\s*)?"));
        const int body = open + kOpen.size();
        const int brace = leadRe.match(text, body, QRegularExpression::NormalMatch,
                                       QRegularExpression::AnchorAtOffsetMatchOption).capturedEnd();
        const int close = text.indexOf(kClose, body, Qt::CaseInsensitive);
        const int nextOpen = text.indexOf(kOpen, body, Qt::CaseInsensitive);
        const bool startsObject = brace >= 0 && brace < text.size() && text.at(brace) == QLatin1Char('{');

        if (!startsObject && (close < 0 || (nextOpen >= 0 && nextOpen < close))) {
            // The tag is only mentioned in prose.
            clean.append(text.mid(pos, body - pos));
            pos = body;
            continue;
        }
        clean.append(text.mid(pos, open - pos));
        pos = body;

        // The end of the JSON object decides, not the first closing tag: the tag may be a part of an argument.
        const int end = startsObject ? jsonObjectEnd(text, brace) : -1;
        QJsonObject obj;
        if (end > 0 && parseCall(text.mid(brace, end - brace), &obj)) {
            static const QRegularExpression tailRe(QStringLiteral("[\\s`}]*</tool_call>"),
                                                   QRegularExpression::CaseInsensitiveOption);
            const QRegularExpressionMatch tail = tailRe.match(text, end, QRegularExpression::NormalMatch,
                                                              QRegularExpression::AnchorAtOffsetMatchOption);
            const int closeAfter = text.indexOf(kClose, end, Qt::CaseInsensitive);
            const int openAfter = text.indexOf(kOpen, end, Qt::CaseInsensitive);
            if (tail.hasMatch()) {
                appendCall(obj);
                pos = tail.capturedEnd();
                continue;
            }
            if (closeAfter < 0 || (openAfter >= 0 && openAfter < closeAfter)) {
                appendCall(obj); // the closing tag is missing
                pos = end;
                continue;
            }
            // Extra text before the closing tag means the object was closed too early and lost its arguments.
        }

        // Unbalanced quotes: try every closing tag in turn.
        bool done = false;
        for (int c = close; startsObject && c >= 0 && !done; c = text.indexOf(kClose, c + 1, Qt::CaseInsensitive)) {
            const QString inner = stripCodeFencesIfAny(text.mid(body, c - body));
            if (parseCall(inner, &obj) || parseUnclosed(inner, &obj)) {
                appendCall(obj);
                pos = c + kClose.size();
                done = true;
            }
        }
        if (done) continue;
        if (close >= 0) {
            appendBroken(stripCodeFencesIfAny(text.mid(body, close - body)));
            pos = close + kClose.size();
            continue;
        }
        const int stop = nextOpen >= 0 ? nextOpen : text.size();
        const QString inner = stripCodeFencesIfAny(text.mid(body, stop - body));
        if (parseUnclosed(inner, &obj)) appendCall(obj);
        else appendBroken(inner);
        pos = stop;
    }
    clean.append(text.mid(pos));

    // 2. Fenced blocks in the remaining text. A json fence may be an ordinary example, so it counts only when
    //    there are no explicit calls and it has exactly the shape of a call.
    const bool acceptJsonFences = calls.isEmpty();
    static const QRegularExpression fenceRe(QStringLiteral("```(tool_call|json)[ \\t]*\\r?\\n\\s*(?=\\{)"),
                                            QRegularExpression::CaseInsensitiveOption);
    static const QSet<QString> callKeys{QStringLiteral("name"), QStringLiteral("arguments"), QStringLiteral("parameters"),
                                        QStringLiteral("input"), QStringLiteral("id"), QStringLiteral("type")};
    QString rest;
    pos = 0;
    for (QRegularExpressionMatch m = fenceRe.match(clean, pos); m.hasMatch(); m = fenceRe.match(clean, pos)) {
        const bool explicitCall = m.captured(1).compare(QLatin1String("tool_call"), Qt::CaseInsensitive) == 0;
        const int start = m.capturedEnd();
        int end = jsonObjectEnd(clean, start);
        const int fenceEnd = clean.indexOf(QStringLiteral("```"), end > 0 ? end : start);
        QJsonObject obj;
        bool ok = end > 0 && parseCall(clean.mid(start, end - start), &obj);
        if (!explicitCall) {
            ok = ok && acceptJsonFences && (obj.value(QStringLiteral("arguments")).isObject() ||
                                            obj.value(QStringLiteral("parameters")).isObject());
            for (const QString &key : obj.keys()) ok = ok && callKeys.contains(key);
        }
        const int blockEnd = fenceEnd >= 0 ? fenceEnd + 3 : clean.size();
        if (ok || explicitCall) {
            rest.append(clean.mid(pos, m.capturedStart() - pos));
            if (ok) appendCall(obj);
            else appendBroken(clean.mid(start, (fenceEnd >= 0 ? fenceEnd : clean.size()) - start).trimmed());
        } else {
            rest.append(clean.mid(pos, blockEnd - pos));
        }
        pos = blockEnd;
    }
    rest.append(clean.mid(pos));

    if (cleanTextOut) {
        *cleanTextOut = rest.trimmed();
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
        return QStringLiteral("CLI не авторизован (%1).\nНажмите «Открыть терминал для входа» или выполните «%2».\n%3\n\nОтвет CLI: %4")
            .arg(QFileInfo(exePath).fileName(), loginCommandHint(type), cliInstallHint(type), combined.left(2000));
    }

    const QString binName = QFileInfo(exePath).fileName();
    QString details = combined.left(4000);
    if (details.isEmpty()) {
        details = QStringLiteral("Процесс завершился с кодом %1 без вывода.").arg(exitCode);
    }

    if (low.contains(QLatin1String("429")) ||
        low.contains(QLatin1String("rate limit")) ||
        low.contains(QLatin1String("too many requests")) ||
        low.contains(QLatin1String("quota")) ||
        low.contains(QLatin1String("usage limit"))) {
        return QStringLiteral("Превышен лимит запросов или квота подписки (%1, код %2). Подождите 1–2 минуты или выберите более лёгкую модель.\n\n%3")
            .arg(binName)
            .arg(exitCode)
            .arg(details);
    }

    if (low.contains(QLatin1String("model not found")) ||
        low.contains(QLatin1String("unknown model")) ||
        low.contains(QLatin1String("invalid model")) ||
        low.contains(QLatin1String("does not exist")) ||
        low.contains(QLatin1String("unsupported model")) ||
        low.contains(QLatin1String("model_not_found")) ||
        low.contains(QLatin1String("not supported for your"))) {
        return QStringLiteral("Указанная модель недоступна или не поддерживается вашей подпиской (%1, код %2). Нажмите «Обновить список» или выберите «auto».\n\n%3")
            .arg(binName)
            .arg(exitCode)
            .arg(details);
    }

    if (low.contains(QLatin1String("econnrefused")) ||
        low.contains(QLatin1String("etimedout")) ||
        low.contains(QLatin1String("enotfound")) ||
        low.contains(QLatin1String("fetch failed")) ||
        low.contains(QLatin1String("certificate")) ||
        low.contains(QLatin1String("self-signed")) ||
        low.contains(QLatin1String("proxy")) ||
        low.contains(QLatin1String("unable to connect"))) {
        return QStringLiteral("Сетевая ошибка или проблема прокси/TLS при обращении %1 к облаку (код %2). Проверьте сеть, VPN и настройки прокси.\n\n%3")
            .arg(binName)
            .arg(exitCode)
            .arg(details);
    }

    return QStringLiteral("Ошибка запуска %1 (код %2): %3")
        .arg(binName)
        .arg(exitCode)
        .arg(details);
}

QString AiCliSubscriptionBackend::formatCliTimeoutError(AiProviderType type,
                                                        const QString &exePath,
                                                        const QString &model,
                                                        int timeoutMs,
                                                        bool isTest,
                                                        bool receivedAnyOutput,
                                                        const QString &stdErrTail,
                                                        const QString &stdOutTail)
{
    const int timeoutSec = qMax(1, (timeoutMs + 500) / 1000);
    const QString binName = exePath.trimmed().isEmpty()
        ? executableBaseName(type)
        : QFileInfo(exePath).fileName();
    const QString modelLabel = model.trimmed().isEmpty() ? QStringLiteral("auto") : model.trimmed();
    const QString loginCmd = loginCommandHint(type);
    const QString errTrim = stdErrTail.trimmed();
    const QString outTrim = stdOutTail.trimmed();
    const QString combined = (errTrim + QLatin1Char('\n') + outTrim).trimmed();
    const QString low = combined.toLower();

    QString diagnosis;
    if (low.contains(QLatin1String("login")) ||
        low.contains(QLatin1String("authenticate")) ||
        low.contains(QLatin1String("authorization")) ||
        low.contains(QLatin1String("sign in")) ||
        low.contains(QLatin1String("browser")) ||
        low.contains(QLatin1String("open the following url")) ||
        low.contains(QLatin1String("device code")) ||
        low.contains(QLatin1String("trust this")) ||
        low.contains(QLatin1String("press enter")) ||
        low.contains(QLatin1String("terms of service"))) {
        diagnosis = QStringLiteral(
            "CLI ожидает интерактивной авторизации или подтверждения в браузере/терминале. "
            "Нажмите «Открыть терминал для входа» (команда «%1») и завершите вход.")
            .arg(loginCmd);
    } else if (low.contains(QLatin1String("429")) ||
               low.contains(QLatin1String("rate limit")) ||
               low.contains(QLatin1String("too many requests")) ||
               low.contains(QLatin1String("quota")) ||
               low.contains(QLatin1String("usage limit"))) {
        diagnosis = QStringLiteral(
            "Сработало ограничение частоты запросов или квоты подписки (rate limit / quota). "
            "Подождите 1–2 минуты или выберите более лёгкую модель.");
    } else if (low.contains(QLatin1String("econnrefused")) ||
               low.contains(QLatin1String("etimedout")) ||
               low.contains(QLatin1String("enotfound")) ||
               low.contains(QLatin1String("econnreset")) ||
               low.contains(QLatin1String("network")) ||
               low.contains(QLatin1String("proxy")) ||
               low.contains(QLatin1String("certificate")) ||
               low.contains(QLatin1String("ssl")) ||
               low.contains(QLatin1String("tls")) ||
               low.contains(QLatin1String("socket hang up")) ||
               low.contains(QLatin1String("unable to connect"))) {
        diagnosis = QStringLiteral(
            "Сетевое подключение к облаку провайдера зависло (проверьте интернет, VPN или настройки прокси).");
    } else if (!receivedAnyOutput) {
        diagnosis = QStringLiteral(
            "Процесс CLI не вернул ни одной строки до истечения таймаута. Возможные причины:\n"
            "• сессия подписки не авторизована или истекла — нажмите «Открыть терминал для входа» (%1);\n"
            "• при первом запуске в рабочей папке CLI ждёт интерактивного подтверждения (например, trust/terms);\n"
            "• запрос блокируется сетью, VPN или корпоративным прокси.")
            .arg(loginCmd);
    } else {
        diagnosis = QStringLiteral(
            "CLI начал передавать ответ, но %1 занял дольше %2 с. "
            "Выберите более быструю модель, снизьте глубину рассуждений (Reasoning) или повторите запрос.")
            .arg(isTest ? QStringLiteral("тестовый отклик") : QStringLiteral("выполнение задачи"))
            .arg(timeoutSec);
    }

    QString msg = QStringLiteral("Превышено время ожидания ответа от CLI %1 (%2 · %3, таймаут %4 с).\n%5")
                      .arg(binName,
                           modelLabel,
                           isTest ? QStringLiteral("тест подключения") : QStringLiteral("запрос чата"))
                      .arg(timeoutSec)
                      .arg(diagnosis);

    const QString tail = !errTrim.isEmpty() ? errTrim : outTrim;
    if (!tail.isEmpty()) {
        msg += QStringLiteral("\n\nПоследний вывод CLI:\n%1").arg(tail.left(600));
    }
    return msg;
}

QString AiCliSubscriptionBackend::StreamAccumulator::filterStreamingToolTags(const QString &chunk)
{
    if (!suppressToolCallStream || chunk.isEmpty()) {
        return chunk;
    }

    static const QStringList openers{QStringLiteral("<tool_call>"), QStringLiteral("```tool_call")};
    static const QStringList closers{QStringLiteral("</tool_call>"), QStringLiteral("```")};

    const QString input = streamTagHoldback + chunk;
    streamTagHoldback.clear();
    QString out;
    int pos = 0;

    while (pos < input.size()) {
        if (insideToolCallTag) {
            const QChar c = input.at(pos);
            if (streamInString) {
                if (streamEscape) streamEscape = false;
                else if (c == QLatin1Char('\\')) streamEscape = true;
                else if (c == QLatin1Char('"')) streamInString = false;
                ++pos;
                continue;
            }
            if (c == streamCloser.at(0)) {
                const QString tail = input.mid(pos, streamCloser.size());
                if (tail.compare(streamCloser, Qt::CaseInsensitive) == 0) {
                    pos += streamCloser.size();
                    insideToolCallTag = false;
                    continue;
                }
                if (streamCloser.startsWith(tail, Qt::CaseInsensitive)) {
                    streamTagHoldback = tail;
                    break;
                }
            }
            if (c == QLatin1Char('"') && streamJsonDepth > 0) streamInString = true;
            else if (c == QLatin1Char('{')) ++streamJsonDepth;
            else if (c == QLatin1Char('}') && streamJsonDepth > 0) --streamJsonDepth;
            ++pos;
            continue;
        }

        int start = -1;
        int kind = 0;
        for (int k = 0; k < openers.size(); ++k) {
            const int at = input.indexOf(openers.at(k), pos, Qt::CaseInsensitive);
            if (at >= 0 && (start < 0 || at < start)) {
                start = at;
                kind = k;
            }
        }
        if (start < 0) {
            // Hold back a tail that may turn out to be the beginning of an opening tag.
            int partial = 0;
            for (const QString &opener : openers) {
                for (int k = qMin(opener.size() - 1, input.size() - pos); k > partial; --k) {
                    if (input.endsWith(opener.left(k), Qt::CaseInsensitive)) {
                        partial = k;
                        break;
                    }
                }
            }
            out.append(input.mid(pos, input.size() - pos - partial));
            streamTagHoldback = input.right(partial);
            break;
        }

        out.append(input.mid(pos, start - pos));
        int after = start + openers.at(kind).size();
        while (after < input.size() && input.at(after).isSpace()) ++after;
        if (after == input.size()) {
            streamTagHoldback = input.mid(start); // not clear yet whether a call follows
            break;
        }
        const QChar next = input.at(after);
        if (next != QLatin1Char('{') && next != QLatin1Char('`')) {
            out.append(input.mid(start, after - start)); // the tag is only mentioned in prose
            pos = after;
            continue;
        }
        pos = after;
        insideToolCallTag = true;
        streamCloser = closers.at(kind);
        streamJsonDepth = 0;
        streamInString = false;
        streamEscape = false;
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
        u.value(QStringLiteral("cache_read_tokens")).toInt(
            u.value(QStringLiteral("cached_input_tokens")).toInt(
                u.value(QStringLiteral("cached")).toInt(0))));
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

    // 0. Google Antigravity CLI (agy) stream-json events ("event": "init" | "step_update" | "result")
    const QString agyEvent = obj.value(QStringLiteral("event")).toString();
    if (!agyEvent.isEmpty()) {
        const QString topConvId = obj.value(QStringLiteral("conversation_id")).toString().trimmed();
        if (!topConvId.isEmpty()) cliSessionId = topConvId;
        if (agyEvent == QLatin1String("init")) {
            return delta;
        }
        if (agyEvent == QLatin1String("step_update")) {
            const QJsonObject su = obj.value(QStringLiteral("step_update")).toObject();
            const QString convId = su.value(QStringLiteral("conversation_id")).toString().trimmed();
            if (!convId.isEmpty()) cliSessionId = convId;
            if (su.contains(QStringLiteral("usage")) && su.value(QStringLiteral("usage")).isObject()) {
                mergeUsageObject(su.value(QStringLiteral("usage")).toObject());
            }
            if (su.value(QStringLiteral("step_type")).toString() == QLatin1String("agent_response")) {
                const QString th = su.value(QStringLiteral("thinking_delta")).toString(
                    su.value(QStringLiteral("thought_delta")).toString());
                if (!th.isEmpty()) {
                    sawReasoningDelta = true;
                    accumulatedReasoning.append(th);
                    delta.reasoningDelta = th;
                }
                const QString txt = su.value(QStringLiteral("text_delta")).toString();
                if (!txt.isEmpty()) {
                    sawTextDelta = true;
                    accumulatedText.append(txt);
                    delta.textDelta = filterStreamingToolTags(txt);
                }
            }
            return delta;
        }
        if (agyEvent == QLatin1String("result")) {
            const QJsonObject res = obj.value(QStringLiteral("result")).toObject();
            const QString convId = res.value(QStringLiteral("conversation_id")).toString().trimmed();
            if (!convId.isEmpty()) cliSessionId = convId;
            if (res.contains(QStringLiteral("usage")) && res.value(QStringLiteral("usage")).isObject()) {
                mergeUsageObject(res.value(QStringLiteral("usage")).toObject());
            }
            const bool isErr = res.value(QStringLiteral("status")).toString().compare(QLatin1String("ERROR"), Qt::CaseInsensitive) == 0;
            const QString resResp = res.value(QStringLiteral("response")).toString();
            if (isErr) {
                const QString errMsg = res.value(QStringLiteral("error")).toString(resResp);
                if (!errMsg.isEmpty()) errorText = errMsg;
            } else {
                errorText.clear();
                if (accumulatedText.isEmpty() && !resResp.isEmpty()) {
                    accumulatedText = resResp;
                    delta.textDelta = filterStreamingToolTags(resResp);
                }
            }
            return delta;
        }
        return delta;
    }

    const QString type = obj.value(QStringLiteral("type")).toString();

    // QUOTA01: remember the remote CLI session id so the next turn can resume statefully.
    // Codex emits {"type":"thread.started","thread_id":"..."}; Claude Code puts
    // session_id into system/init, assistant and result stream-json events.
    if (type == QLatin1String("thread.started")) {
        QString tid = obj.value(QStringLiteral("thread_id")).toString().trimmed();
        if (tid.isEmpty()) tid = obj.value(QStringLiteral("session_id")).toString().trimmed();
        if (!tid.isEmpty()) cliSessionId = tid;
        return delta;
    }
    if (type == QLatin1String("system") || type == QLatin1String("init") ||
        type == QLatin1String("result") || type == QLatin1String("assistant")) {
        QString sid = obj.value(QStringLiteral("session_id")).toString().trimmed();
        if (sid.isEmpty() && obj.value(QStringLiteral("message")).isObject()) {
            sid = obj.value(QStringLiteral("message")).toObject()
                      .value(QStringLiteral("session_id")).toString().trimmed();
        }
        if (!sid.isEmpty()) cliSessionId = sid;
    }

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
        if (msg.value(QStringLiteral("stop_reason")).isString()) {
            stopReason = msg.value(QStringLiteral("stop_reason")).toString();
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
        errorText.clear(); // the CLI has recovered (Codex reports a lost connection as an error, then reconnects)
        return delta;
    }

    if (type == QLatin1String("message") &&
        obj.value(QStringLiteral("role")).toString() == QLatin1String("assistant")) {
        const QString content = obj.value(QStringLiteral("content")).toString();
        if (!content.isEmpty()) {
            const bool isDelta = obj.value(QStringLiteral("delta")).toBool(false);
            if (isDelta) {
                sawTextDelta = true;
                accumulatedText.append(content);
                delta.textDelta = filterStreamingToolTags(content);
            } else if (!sawTextDelta) {
                accumulatedText.append(content);
                delta.textDelta = filterStreamingToolTags(content);
            }
        }
        return delta;
    }

    // 3. Unified result / error events across CLIs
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
        } else {
            errorText.clear();
            if (accumulatedText.isEmpty() && !resText.isEmpty()) {
                accumulatedText = resText;
                delta.textDelta = filterStreamingToolTags(resText);
            }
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
    resp.cliSessionId = cliSessionId;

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
    const bool interrupted = exitCode != 0 || !errorText.isEmpty();
    AiLlmClient::applyFinishReason(resp, stopReason, accumulatedText);
    if (interrupted && resp.incompleteReason.isEmpty()) resp.incompleteReason = QStringLiteral("interrupted");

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
