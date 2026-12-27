#ifndef AIINCREMENTALCHECKRUNNER_H
#define AIINCREMENTALCHECKRUNNER_H

#include "AiCore_global.h"
#include "runtime/AiProjectSemanticGraph.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

class IAiHostBridge;

struct AICORE_EXPORT AiIncrementalCheckRequest {
    QString projectRoot;
    QString graphDbPath;
    QStringList changedFiles; // Empty = auto-detect delta against previous SQLite graph state
    int maxHops = 2;
    bool failOnWarnings = false;
    QString junitXmlPath;
    QString markdownReportPath;
    int hostProjectId = 0;
    IAiHostBridge *hostBridge = nullptr;
};

struct AICORE_EXPORT AiIncrementalFinding {
    QString severity; // "error" | "warning" | "info"
    QString code;
    QString linkKey;
    QString summary;
    AiGraphLocator locatorA;
    AiGraphLocator locatorB;
    QJsonObject details;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIncrementalCheckResult {
    bool ok = false;
    bool cancelled = false;
    bool complete = true;
    QString projectRoot;
    QString graphDbPath;
    QStringList changedFilesDetected;
    QStringList checkedSubgraphFiles;
    QStringList skippedUnchangedFiles;
    QList<AiIncrementalFinding> findings;
    int blockingCount = 0;
    int warningCount = 0;
    int infoCount = 0;
    int parsedFilesCount = 0;
    qint64 elapsedMs = 0;
    QString junitXml;
    QString markdownReport;
    QString error;

    QJsonObject toJson() const;
};

/// Event-driven incremental engineering CI check runner.
/// Updates only modified files in AiProjectSemanticGraph, computes the affected subgraph closure
/// (XRefs, marks, specs, project_twin.json), runs fast deterministic checks strictly on affected nodes,
/// and exports JSON verdict, JUnit XML (GitLab CI / GitHub Actions), and Markdown (DMS card).
class AICORE_EXPORT AiIncrementalCheckRunner
{
public:
    static AiIncrementalCheckResult run(const AiIncrementalCheckRequest &req);
    static QString renderJunitXml(const AiIncrementalCheckResult &res);
    static QString renderMarkdownReport(const AiIncrementalCheckResult &res);
};

#endif // AIINCREMENTALCHECKRUNNER_H
