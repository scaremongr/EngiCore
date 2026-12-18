#pragma once

#include "AiBuildingIr.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiTwinDwgExtractionOptions
{
    QString projectId;
    QString projectName;
    QString projectCode;
    QString stage;
    QString levelId = QStringLiteral("L1");
    QString outputPath;
    QString projectRoot;
    QString discipline;
    double datumDedupeMm = 25.0;
    bool writeOutput = false;
};

struct AICORE_EXPORT AiTwinDwgExtractionResult
{
    bool ok = false;
    QString error;
    AiBuildingIr ir;
    QJsonObject twinJson;
    QJsonArray sourceSummaries;
    QString writtenPath;
    QStringList warnings;

    QJsonObject toJson() const;
};

/// SYNC06 reverse DWG -> IR extractor: extracts datums, closed contours/rooms,
/// block inserts, tables, and Paper Space title metadata from one or more existing DWGs
/// into a canonical partial/full project_twin.json with linked artifact SHA-256 hashes.
class AICORE_EXPORT AiTwinDwgExtractor
{
public:
    static AiTwinDwgExtractionResult extractFromFiles(
        const QStringList &dwgPaths,
        const AiTwinDwgExtractionOptions &opts = AiTwinDwgExtractionOptions());

    static AiTwinDwgExtractionResult mergeExtractedPayloads(
        const QList<QJsonObject> &extractedPayloads,
        const QStringList &sourcePaths,
        const AiTwinDwgExtractionOptions &opts = AiTwinDwgExtractionOptions());
};
