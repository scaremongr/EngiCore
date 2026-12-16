#ifndef AICHANGEREGISTERSERVICE_H
#define AICHANGEREGISTERSERVICE_H

#include "AiCore_global.h"
#include "AiPackageSnapshot.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

struct AICORE_EXPORT AiChangeRegisterRequest {
    QString previousLabel = QStringLiteral("Предыдущая ревизия");
    QString previousRootDir;
    QJsonArray previousEntries; // [{file_path, logical_id?, revision?, relative_path?, role?}]

    QString currentLabel = QStringLiteral("Текущая ревизия");
    QString currentRootDir;
    QJsonArray currentEntries;  // [{file_path, logical_id?, revision?, relative_path?, role?}]

    QList<AiManualRevisionBinding> manualBindings;
    QString countingScope = QStringLiteral("model_only");
    bool dedupPaperRepeats = false;
    QJsonObject projectDictionary;
    QJsonArray allowedUnits;
    bool checkNorms = false;
    bool checkDwgClashes = false;

    /// Optional JSON from a prior run; when present, open remarks from it form the recheck baseline.
    /// When empty, open remarks from auditing `previousEntries` serve as the baseline.
    QJsonObject previousRegisterJson;

    static bool fromManifestJson(const QJsonObject &manifest,
                                 const QString &baseDir,
                                 AiChangeRegisterRequest &out,
                                 QString *errOut = nullptr);
};

struct AICORE_EXPORT AiChangeRegisterResult {
    bool ok = false;
    bool cancelled = false;
    QString error;

    bool complete = false;
    bool stale = false;
    QString verificationStatus; // "verified" | "partial" | "stale"

    int openRemarksCount = 0;
    int newRemarksCount = 0;
    int recurringRemarksCount = 0;
    int closedRemarksCount = 0;
    int unknownRemarksCount = 0;
    int uncheckedCount = 0;

    QJsonObject registerJson;
};

/// Shared headless verification & two-revision change-register service (B05/B06/B07).
/// Zero dependency on QtWidgets, LLM clients, bridge, scheduler, or host DB.
class AICORE_EXPORT AiChangeRegisterService
{
public:
    static AiChangeRegisterResult run(const AiChangeRegisterRequest &request);
    static bool exportJson(const QJsonObject &registerJson, const QString &jsonPath, QString *errOut = nullptr);
    static bool exportXlsx(const QJsonObject &registerJson, const QString &xlsxPath, QString *errOut = nullptr);
};

#endif // AICHANGEREGISTERSERVICE_H
