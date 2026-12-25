#ifndef AIBIMENGINE_H
#define AIBIMENGINE_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>

/// Pure-C++ OpenBIM IFC2x3 / IFC4 / IFC4X3 (ISO 10303-21 STEP) engine for VProject AI.
/// Runs 100% locally without Revit, Navisworks, Solibri, Python, or external binaries.
/// Supports:
/// - MGE / SP 333 entrance-control audit (spatial hierarchy, GlobalId uniqueness, units,
///   coordinates, IfcSpace completeness, PropertySets / KSI classifications, Excel report,
///   and auto-drafted Russian MGE BIM Help text);
/// - Element BOQ & per-storey Room Explication extraction (+ GOST Excel Pro export);
/// - GlobalId-based Revision Diff between two IFC versions (added / deleted / modified).
class AICORE_EXPORT AiBimEngine
{
public:
    /// Decodes ISO 10303-21 STEP string escapes (\X2\...\X0\ UTF-16BE Cyrillic, \X4\...\X0\, \X\HH, '').
    static QString decodeStepString(const QString &raw);

    /// Performs MGE / SP 333 entrance-control audit on a local .ifc file.
    static QJsonObject auditIfcModel(const QJsonObject &args);

    /// Extracts per-storey rooms (IfcSpace) and building/MEP element BOQ from a local .ifc file.
    /// Optionally writes a formatted multi-sheet Excel workbook with live =SUM formulas.
    static QJsonObject extractIfcBoq(const QJsonObject &args);

    /// Compares two versions of an IFC model by GlobalId (added / deleted / modified elements).
    static QJsonObject diffIfcModels(const QJsonObject &args);

    /// BIM3D01: Exports a validated Building IR v1 project_twin.json (or twin_json) to IFC4/IFC2X3 STEP.
    static QJsonObject buildIfcFromTwin(const QJsonObject &args);

    /// BIM3D02: Deterministically slices 3D IFC plans, sections, and 4 facades into 2D DWG via AiDwgEngine.
    static QJsonObject sliceIfcToDwg(const QJsonObject &args);

    /// BIM3D03: Renders multi-angle headless PNG views from 3D IFC for Vision inspection.
    static QJsonObject renderIfcViews(const QJsonObject &args);

    /// W3-13: 3D spatial clash detection (AiSpatialClashEngine) with optional BCF 2.1/3.0 export & IDS check (AiBcfIssueExporter).
    static QJsonObject detectIfcClashes(const QJsonObject &args);

    /// W3-13: MEP network graph extraction and normative calculation verification (AiMepGraphExtractor + AiMepGraphCalcVerifier).
    static QJsonObject verifyMepGraph(const QJsonObject &args);

    /// W3-13: Cross-source reconciliation (AiCrossSourceLinker) and optional incremental discipline register evaluation.
    static QJsonObject linkCrossSourceRevisions(const QJsonObject &args);
};

#endif // AIBIMENGINE_H
