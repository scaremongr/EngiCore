#ifndef AIIFCBUILDER_H
#define AIIFCBUILDER_H

#include "AiCore_global.h"
#include "twin/AiBuildingIr.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiIfcBuildOptions
{
    QString schema = QStringLiteral("IFC4"); // "IFC4" or "IFC2X3"
    QString outputPath;
    QString author = QStringLiteral("AiCore");
    QString organization = QStringLiteral("EngiCore");
    bool failOnValidationErrors = true;
    bool includeSpaces = true;
    bool includeSlabsAndRoof = true;
    bool includeMep = true;
    bool includeOpenings = true;
};

struct AICORE_EXPORT AiIfcBuildResult
{
    bool ok = false;
    QString error;
    QString outputPath;
    QString schema;
    QString irSha256;
    QString ifcSha256;
    int stepEntityCount = 0;
    int storeyCount = 0;
    int wallCount = 0;
    int slabCount = 0;
    int openingVoidCount = 0;
    int windowCount = 0;
    int doorCount = 0;
    int stairCount = 0;
    int roofCount = 0;
    int spaceCount = 0;
    int mepCount = 0;
    int proxyCount = 0;
    int totalElementCount = 0;
    int systemCount = 0;
    int flowSegmentCount = 0;
    int flowTerminalCount = 0;
    int footingCount = 0;
    int columnCount = 0;
    int beamCount = 0;
    int memberCount = 0;
    int structuralCount = 0;
    QStringList warnings;    // что не выгружено или выгружено иначе, чем в модели
    QStringList assumptions; // что принято условно, потому что в модели этого нет

    QJsonObject toJson() const;
};

/// Pure-C++20 ISO 10303-21 STEP / OpenBIM IFC4 & IFC2X3 generator from validated AiBuildingIr.
/// Emits complete spatial hierarchy (IfcProject -> IfcSite -> IfcBuilding -> IfcBuildingStorey),
/// explicit SI millimeter units, 3D IfcExtrudedAreaSolid representations, opening voids + fills,
/// PropertySets, material and mark, Qto_*BaseQuantities net of openings, IfcFlowSegment / IfcFlowTerminal runs
/// grouped into IfcSystem, and UTF-16BE \X2\...\X0\ Cyrillic text encoding.
/// Only what the model says is written: fire ratings, classification codes and the like are never made up.
/// GlobalIds depend on the project code and the ids of the objects, so they survive edits of the model.
class AICORE_EXPORT AiIfcBuilder
{
public:
    /// Encodes arbitrary Unicode text to ISO 10303-21 STEP string interior (escaping '', \\, \X2\...\X0\).
    static QString encodeStepString(const QString &text);

    /// Produces a deterministic valid 22-char IFC Base64 GlobalId from an arbitrary seed string.
    static QString deterministicGlobalId(const QString &seed);

    /// Builds and writes an IFC STEP file from an in-memory AiBuildingIr.
    static bool buildFromBuildingIr(const AiBuildingIr &ir,
                                    const AiIfcBuildOptions &opts,
                                    AiIfcBuildResult &out);

    /// Loads project_twin.json and exports an IFC STEP file.
    static bool buildFromTwinFile(const QString &twinFilePath,
                                  const AiIfcBuildOptions &opts,
                                  AiIfcBuildResult &out);
};

#endif // AIIFCBUILDER_H
