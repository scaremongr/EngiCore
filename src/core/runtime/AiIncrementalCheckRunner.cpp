#include "AiIncrementalCheckRunner.h"

#include "AiHostBridge.h"
#include "AiToolCancellation.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QSet>
#include <QXmlStreamWriter>
#include <algorithm>

namespace {

QString resolveAgainstRoot(const QString &root, const QString &path)
{
    const QFileInfo fi(path);
    if (fi.isAbsolute()) return QDir::cleanPath(fi.absoluteFilePath());
    return QDir::cleanPath(QDir(root).filePath(path));
}

bool writeTextFileAtomic(const QString &path, const QString &text, QString *errOut)
{
    const QFileInfo fi(path);
    if (!fi.absolutePath().isEmpty() && !QDir().mkpath(fi.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Cannot create output directory: %1").arg(fi.absolutePath());
        return false;
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Cannot open file for writing: %1").arg(path);
        return false;
    }
    f.write(text.toUtf8());
    return true;
}

} // namespace

QJsonObject AiIncrementalFinding::toJson() const
{
    QJsonObject o{
        {QStringLiteral("severity"), severity},
        {QStringLiteral("code"), code},
        {QStringLiteral("link_key"), linkKey},
        {QStringLiteral("summary"), summary},
        {QStringLiteral("locator_a"), locatorA.toJson()}
    };
    if (!locatorB.filePath.isEmpty() || locatorB.hostDocId > 0) {
        o.insert(QStringLiteral("locator_b"), locatorB.toJson());
    }
    if (!details.isEmpty()) o.insert(QStringLiteral("details"), details);
    return o;
}

QJsonObject AiIncrementalCheckResult::toJson() const
{
    QJsonArray changedArr, checkedArr, skippedArr, findingsArr;
    for (const QString &s : changedFilesDetected) changedArr.append(s);
    for (const QString &s : checkedSubgraphFiles) checkedArr.append(s);
    for (const QString &s : skippedUnchangedFiles) skippedArr.append(s);
    for (const auto &f : findings) findingsArr.append(f.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("project_root"), projectRoot},
        {QStringLiteral("graph_db_path"), graphDbPath},
        {QStringLiteral("changed_files_detected"), changedArr},
        {QStringLiteral("checked_subgraph_files"), checkedArr},
        {QStringLiteral("skipped_unchanged_files"), skippedArr},
        {QStringLiteral("checked_subgraph_count"), checkedSubgraphFiles.size()},
        {QStringLiteral("skipped_unchanged_count"), skippedUnchangedFiles.size()},
        {QStringLiteral("parsed_files_count"), parsedFilesCount},
        {QStringLiteral("findings_count"), findings.size()},
        {QStringLiteral("findings"), findingsArr},
        {QStringLiteral("blocking_count"), blockingCount},
        {QStringLiteral("warning_count"), warningCount},
        {QStringLiteral("info_count"), infoCount},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("error"), error}
    };
}

AiIncrementalCheckResult AiIncrementalCheckRunner::run(const AiIncrementalCheckRequest &req)
{
    QElapsedTimer timer;
    timer.start();

    AiIncrementalCheckResult res;
    res.projectRoot = req.projectRoot.trimmed();
    if (AiToolCancellation::isCancelled()) {
        res.cancelled = true;
        res.error = QStringLiteral("Incremental check cancelled.");
        res.elapsedMs = timer.elapsed();
        return res;
    }

    const bool useHostDms = (req.hostProjectId > 0 && req.hostBridge != nullptr);
    if (!useHostDms && (res.projectRoot.isEmpty() || !QFileInfo(res.projectRoot).isDir())) {
        res.error = QStringLiteral("Invalid or missing project root directory: %1").arg(res.projectRoot);
        res.elapsedMs = timer.elapsed();
        return res;
    }

    res.graphDbPath = req.graphDbPath.trimmed().isEmpty()
        ? AiProjectSemanticGraph::defaultDbPathForProjectRoot(
              res.projectRoot.isEmpty() ? QDir::tempPath() : res.projectRoot)
        : req.graphDbPath.trimmed();

    AiProjectSemanticGraph graph(res.graphDbPath);
    QString initErr;
    if (!graph.ensureInitialized(false, nullptr, &initErr)) {
        res.error = initErr;
        res.elapsedMs = timer.elapsed();
        return res;
    }

    const QList<AiGraphDocumentRecord> priorDocs = graph.listDocuments();
    const bool coldStart = priorDocs.isEmpty();

    AiProjectGraphIndexOptions idxOpts;
    QStringList resolvedExplicitChanged;
    if (!req.changedFiles.isEmpty() && !useHostDms) {
        for (const QString &cf : req.changedFiles) {
            const QString trimmed = cf.trimmed();
            if (trimmed.isEmpty()) continue;
            const QString abs = resolveAgainstRoot(res.projectRoot, trimmed);
            if (!resolvedExplicitChanged.contains(abs)) {
                resolvedExplicitChanged.append(abs);
            }
        }
        if (!coldStart) {
            idxOpts.onlyFiles = resolvedExplicitChanged;
        }
    }

    AiProjectGraphIndexStats idxStats;
    if (useHostDms) {
        idxStats = graph.indexHostProject(req.hostBridge, req.hostProjectId, QString(), idxOpts);
    } else {
        idxStats = graph.indexDirectory(res.projectRoot, idxOpts);
    }

    if (idxStats.cancelled || AiToolCancellation::isCancelled()) {
        res.cancelled = true;
        res.error = QStringLiteral("Incremental check cancelled.");
        res.elapsedMs = timer.elapsed();
        return res;
    }
    if (!idxStats.ok) {
        res.error = idxStats.error.isEmpty() ? QStringLiteral("Project graph update failed.") : idxStats.error;
        res.elapsedMs = timer.elapsed();
        return res;
    }

    res.parsedFilesCount = idxStats.parsedDocuments;

    // Load updated document map
    const QList<AiGraphDocumentRecord> allDocs = graph.listDocuments();
    QHash<QString, AiGraphDocumentRecord> docByKey;
    for (const auto &d : allDocs) docByKey.insert(d.docKey, d);

    // Determine changed doc keys
    QSet<QString> changedDocKeys;
    if (!resolvedExplicitChanged.isEmpty()) {
        for (const QString &abs : resolvedExplicitChanged) {
            changedDocKeys.insert(AiProjectSemanticGraph::canonicalDocKeyForFile(abs));
        }
    } else {
        for (const QString &dk : idxStats.updatedDocKeys) changedDocKeys.insert(dk);
        for (const QString &dk : idxStats.removedDocKeys) changedDocKeys.insert(dk);
    }

    QStringList changedDisplay;
    for (const QString &dk : changedDocKeys) {
        const auto it = docByKey.constFind(dk);
        changedDisplay.append(it != docByKey.constEnd() ? it.value().filePath : dk);
    }
    changedDisplay.sort(Qt::CaseInsensitive);
    res.changedFilesDetected = changedDisplay;

    // Compute affected subgraph closure via Impact BFS from each changed file
    QSet<QString> checkedDocKeys;
    const int hops = std::clamp(req.maxHops, 1, 4);
    for (const QString &dk : changedDocKeys) {
        if (AiToolCancellation::isCancelled()) {
            res.cancelled = true;
            res.error = QStringLiteral("Incremental check cancelled.");
            res.elapsedMs = timer.elapsed();
            return res;
        }
        if (docByKey.contains(dk)) {
            checkedDocKeys.insert(dk);
            AiGraphImpactRequest iReq;
            iReq.target = dk;
            iReq.maxHops = hops;
            const AiGraphImpactResult imp = graph.analyzeImpact(iReq);
            if (imp.ok) {
                for (const auto &ad : imp.affectedDocuments) {
                    checkedDocKeys.insert(ad.docKey);
                }
            }
        }
    }

    // Partition project documents into checkedSubgraphFiles vs skippedUnchangedFiles
    for (const auto &d : allDocs) {
        if (checkedDocKeys.contains(d.docKey)) {
            res.checkedSubgraphFiles.append(d.filePath);
        } else {
            res.skippedUnchangedFiles.append(d.filePath);
        }
    }
    res.checkedSubgraphFiles.sort(Qt::CaseInsensitive);
    res.skippedUnchangedFiles.sort(Qt::CaseInsensitive);

    // Run deterministic checks ONLY on the affected subgraph
    if (!checkedDocKeys.isEmpty()) {
        // 1. Report any parse errors on affected documents
        for (const QString &dk : checkedDocKeys) {
            const auto it = docByKey.constFind(dk);
            if (it != docByKey.constEnd() && it.value().status != QLatin1String("ok")) {
                res.complete = false;
                AiIncrementalFinding f;
                f.severity = QStringLiteral("error");
                f.code = QStringLiteral("parse_error");
                f.linkKey = QFileInfo(it.value().filePath).fileName();
                f.summary = QStringLiteral("Ошибка чтения файла %1: %2")
                                .arg(QFileInfo(it.value().filePath).fileName(), it.value().errorText);
                f.locatorA.filePath = it.value().filePath;
                f.locatorA.hostDocId = it.value().hostDocId;
                res.findings.append(std::move(f));
            }
        }

        // 2. Graph health/consistency checks scoped strictly to affected subgraph
        QSet<QString> checkedNormPaths;
        for (const QString &dk : checkedDocKeys) {
            checkedNormPaths.insert(dk);
            if (docByKey.contains(dk)) {
                checkedNormPaths.insert(AiProjectSemanticGraph::canonicalDocKeyForFile(docByKey[dk].filePath));
            }
        }

        const AiGraphHealthReport hRep = graph.checkHealthAndRevisions();
        if (hRep.ok) {
            for (const auto &iss : hRep.issues) {
                const QString keyA = iss.locatorA.hostDocId > 0
                    ? AiProjectSemanticGraph::canonicalDocKeyForHostDoc(iss.locatorA.hostDocId)
                    : AiProjectSemanticGraph::canonicalDocKeyForFile(iss.locatorA.filePath);
                const QString keyB = iss.locatorB.hostDocId > 0
                    ? AiProjectSemanticGraph::canonicalDocKeyForHostDoc(iss.locatorB.hostDocId)
                    : (iss.locatorB.filePath.isEmpty()
                           ? QString()
                           : AiProjectSemanticGraph::canonicalDocKeyForFile(iss.locatorB.filePath));

                const bool touchesSubgraph =
                    checkedNormPaths.contains(keyA) ||
                    (!keyB.isEmpty() && checkedNormPaths.contains(keyB));
                if (!touchesSubgraph) continue;

                AiIncrementalFinding f;
                f.severity = iss.severity;
                f.code = iss.code;
                f.linkKey = iss.linkKey;
                f.summary = iss.summary;
                f.locatorA = iss.locatorA;
                f.locatorB = iss.locatorB;
                f.details = iss.details;
                res.findings.append(std::move(f));
            }
        }
    }

    for (const auto &f : res.findings) {
        if (f.severity == QLatin1String("error")) {
            res.blockingCount++;
        } else if (f.severity == QLatin1String("warning")) {
            res.warningCount++;
            if (req.failOnWarnings) res.blockingCount++;
        } else {
            res.infoCount++;
        }
    }

    res.ok = true;
    res.elapsedMs = timer.elapsed();
    res.junitXml = renderJunitXml(res);
    res.markdownReport = renderMarkdownReport(res);

    QString ioErr;
    if (!req.junitXmlPath.trimmed().isEmpty()) {
        if (!writeTextFileAtomic(req.junitXmlPath.trimmed(), res.junitXml, &ioErr)) {
            res.ok = false;
            res.error = ioErr;
        }
    }
    if (!req.markdownReportPath.trimmed().isEmpty()) {
        if (!writeTextFileAtomic(req.markdownReportPath.trimmed(), res.markdownReport, &ioErr)) {
            res.ok = false;
            res.error = ioErr;
        }
    }
    return res;
}

QString AiIncrementalCheckRunner::renderJunitXml(const AiIncrementalCheckResult &res)
{
    QString xml;
    QXmlStreamWriter w(&xml);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("testsuites"));
    w.writeStartElement(QStringLiteral("testsuite"));
    w.writeAttribute(QStringLiteral("name"), QStringLiteral("AiCoreCheck.Incremental"));

    // Group findings by primary file
    QHash<QString, QList<AiIncrementalFinding>> byFile;
    for (const auto &f : res.findings) {
        const QString fk = f.locatorA.filePath.isEmpty() ? QStringLiteral("(project)") : f.locatorA.filePath;
        byFile[fk].append(f);
    }

    QStringList testFiles = res.checkedSubgraphFiles;
    for (auto it = byFile.constBegin(); it != byFile.constEnd(); ++it) {
        if (!testFiles.contains(it.key())) testFiles.append(it.key());
    }
    if (testFiles.isEmpty()) {
        testFiles.append(QStringLiteral("incremental_no_changes"));
    }

    int failures = 0;
    for (const QString &tf : testFiles) {
        for (const auto &f : byFile.value(tf)) {
            if (f.severity == QLatin1String("error") || f.severity == QLatin1String("warning")) {
                failures++;
                break;
            }
        }
    }

    w.writeAttribute(QStringLiteral("tests"), QString::number(testFiles.size()));
    w.writeAttribute(QStringLiteral("failures"), QString::number(failures));
    w.writeAttribute(QStringLiteral("skipped"), QString::number(res.skippedUnchangedFiles.size()));
    w.writeAttribute(QStringLiteral("time"), QString::number(static_cast<double>(res.elapsedMs) / 1000.0, 'f', 3));

    for (const QString &tf : testFiles) {
        w.writeStartElement(QStringLiteral("testcase"));
        w.writeAttribute(QStringLiteral("classname"), QStringLiteral("AiCore.IncrementalCI"));
        w.writeAttribute(QStringLiteral("name"), QFileInfo(tf).fileName().isEmpty() ? tf : QFileInfo(tf).fileName());

        const auto fileFindings = byFile.value(tf);
        QStringList msgs;
        QString firstType;
        for (const auto &f : fileFindings) {
            if (f.severity == QLatin1String("error") || f.severity == QLatin1String("warning")) {
                if (firstType.isEmpty()) firstType = f.code;
                QString line = QStringLiteral("[%1/%2] %3 (%4)")
                                   .arg(f.severity, f.code, f.summary, f.locatorA.humanLabel());
                if (!f.locatorB.filePath.isEmpty() || f.locatorB.hostDocId > 0) {
                    line += QStringLiteral(" <-> %1").arg(f.locatorB.humanLabel());
                }
                msgs << line;
            }
        }
        if (!msgs.isEmpty()) {
            w.writeStartElement(QStringLiteral("failure"));
            w.writeAttribute(QStringLiteral("type"), firstType);
            w.writeAttribute(QStringLiteral("message"), msgs.first());
            w.writeCharacters(msgs.join(QLatin1Char('\n')));
            w.writeEndElement();
        }
        w.writeEndElement();
    }

    w.writeEndElement(); // testsuite
    w.writeEndElement(); // testsuites
    w.writeEndDocument();
    return xml;
}

QString AiIncrementalCheckRunner::renderMarkdownReport(const AiIncrementalCheckResult &res)
{
    QStringList lines;
    const QString verdict = !res.ok
        ? QStringLiteral("ОШИБКА")
        : (res.blockingCount > 0
               ? QStringLiteral("ЕСТЬ БЛОКИРУЮЩИЕ ЗАМЕЧАНИЯ (%1)").arg(res.blockingCount)
               : (res.warningCount > 0
                      ? QStringLiteral("ПРЕДУПРЕЖДЕНИЯ (%1)").arg(res.warningCount)
                      : QStringLiteral("ПРОЙДЕНО БЕЗ ЗАМЕЧАНИЙ")));

    lines << QStringLiteral("## Инкрементальная проверка комплекта — %1").arg(verdict);
    lines << QString();
    lines << QStringLiteral("- **Затронутый подграф:** %1 файл(ов) (перепарсено: %2)")
                 .arg(res.checkedSubgraphFiles.size())
                 .arg(res.parsedFilesCount);
    lines << QStringLiteral("- **Пропущено без изменений:** %1 файл(ов)")
                 .arg(res.skippedUnchangedFiles.size());
    lines << QStringLiteral("- **Замечания:** блокирующих `%1`, предупреждений `%2`, время `%3 мс`")
                 .arg(res.blockingCount)
                 .arg(res.warningCount)
                 .arg(res.elapsedMs);

    if (!res.findings.isEmpty()) {
        lines << QString();
        lines << QStringLiteral("| Серьёзность | Код | Описание | Локатор A | Локатор B |");
        lines << QStringLiteral("|---|---|---|---|---|");
        for (const auto &f : res.findings) {
            lines << QStringLiteral("| `%1` | `%2` | %3 | `%4` | `%5` |")
                         .arg(f.severity,
                              f.code,
                              QString(f.summary).replace(QLatin1Char('|'), QStringLiteral("\\|")),
                              f.locatorA.humanLabel(),
                              f.locatorB.humanLabel());
        }
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}
