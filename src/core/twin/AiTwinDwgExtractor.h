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
    /// Пусто: определить по чертежу. Иначе "aec_building_v1" или "mech_assembly_v1".
    QString domain;
    double datumDedupeMm = 25.0;
    bool writeOutput = false;
    bool replaceExisting = false;
    /// mm, cm, m, in, ft; empty: the units declared in the file ($INSUNITS).
    QString units;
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
    QStringList assumptions; ///< values that are not on the drawing

    QJsonObject toJson() const;
};

/// SYNC06 reverse DWG -> IR extractor: extracts datums, closed contours/rooms,
/// block inserts, tables, and Paper Space title metadata from one or more existing DWGs
/// into a canonical partial/full project_twin.json with linked artifact SHA-256 hashes.
///
/// S6-04: walls come from pairs of parallel face lines (80..650 mm apart, exact thickness,
/// axes joined at corners), doors and windows from face gaps and INSERT blocks. A sheet with a
/// parts list and position leaders and without walls becomes a mech_assembly_v1 model.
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
