#ifndef AIDWGENGINE_H
#define AIDWGENGINE_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

/// Hybrid universal DWG/DXF engine for AiLib (zero dependency on AcadLib/ProcessDWG):
///  - Layer 1 (always available, no AutoCAD needed): standalone AiDwgCore.exe (ACadSharp, MIT)
///    for fast inspection, engineering audit (overridden dims, stamps, XRefs, layers, norms,
///    quantities), 2D PNG rendering for Vision, and clean DWG editing.
///  - Layer 2 (auto-detected via registry for any AutoCAD 2013-2026+): pure accoreconsole.exe
///    + version-agnostic AutoLISP for lossless editing of drawings containing proxy entities
///    (SPDS GraphiCS / Civil 3D / MagiCAD), reference PDF plotting, and full AUDIT/PURGE.
class AICORE_EXPORT AiDwgEngine
{
public:
    static QString findDwgCoreExe();
    static QString findAcCoreConsole(const QString &overridePath = QString());
    static QJsonObject capabilities();
    static void shutdownServer();

    static QJsonObject inspectDwg(const QJsonObject &args);
    static QJsonObject extractAllBlockInserts(const QJsonObject &args);
    static QJsonObject auditDwg(const QJsonObject &args);
    static QJsonObject evaluateDrawingQuality(const QString &dwgPath, const QJsonObject &extraArgs = QJsonObject());
    static QJsonObject extractTwinFromDwg(const QString &dwgPath, const QJsonObject &extraArgs = QJsonObject());
    static QJsonObject renderDwgPreview(const QJsonObject &args);
    static QJsonObject renderDwgRegion(const QJsonObject &args);
    static QJsonObject renderDwgInteractiveScene(const QJsonObject &args);
    static QJsonObject renderDwgInteractiveTile(const QJsonObject &args);
    static QJsonObject extractSpecBatch(const QJsonObject &args);

    static QJsonObject buildDwgDrawing(const QJsonObject &args);
    static QJsonObject modifyDwgGeometry(const QJsonObject &args);
    static QJsonObject queryDwgSpatial(const QJsonObject &args);
    static QJsonObject queryDwgSnaps(const QJsonObject &args);
    static QJsonObject cleanupDwgGeometry(const QJsonObject &args);
    static QJsonObject diffDwgDrawings(const QJsonObject &args);
    static QJsonObject convertCadBim(const QJsonObject &args);
    static QJsonObject coordinateDwgDrawings(const QJsonObject &args);
    static QJsonObject analyzeMepNetwork(const QJsonObject &args);
    static QJsonObject extractDwgBlockCatalog(const QJsonObject &args);
    static QJsonObject extractDwgTemplate(const QJsonObject &args);
    static QJsonObject publishDwgAlbum(const QJsonObject &args);
    static QJsonObject extractDwgBoq(const QJsonObject &args);
    static QJsonObject autoDimensionDwg(const QJsonObject &args);
    static QJsonObject editDwgAttributes(const QJsonObject &args);
    static QJsonObject replaceDwgText(const QJsonObject &args);
    static QJsonObject fixDwgLayers(const QJsonObject &args);
    static QJsonObject auditPurgeDwg(const QJsonObject &args);
    static QJsonObject manageDwgLayerState(const QJsonObject &args);
    static QJsonObject runAutocadScript(const QJsonObject &args);
    static QJsonObject manageDwgPlotStyle(const QJsonObject &args);
    static QJsonObject packageDwgEtransmit(const QJsonObject &args);
    static QJsonObject manageDwgTables(const QJsonObject &args);
    static QJsonObject extractDwgData(const QJsonObject &args);
    static QJsonObject exportDwgWblock(const QJsonObject &args);
    static QJsonObject inspectCadPattern(const QJsonObject &args);
    static QJsonObject runDwgBatch(const QJsonArray &steps, bool stopOnError = true, int timeoutMs = 90000);
    static QJsonObject mergePdfLossless(const QJsonObject &args);
    static QJsonObject applyOptionalUpload(const QString &outPath, int srcPlotId, const QJsonObject &args);
    static int cleanupTempFiles(int maxAgeHours = 24);

    /// Content-addressed persistent local disk cache for VProject DWG/DXF BLOBs (`dwg_blob_cache/`).
    /// Must be called on the main GUI thread (uses `dbCon`). Returns stable paths so AiDwgCore's
    /// DocumentSessionCache & R-Tree achieve 100% cache hits across consecutive CAD operations.
    static bool prepareCachedPlotDwg(int plotId,
                                     QString &outPath,
                                     quint64 *outDwgId = nullptr,
                                     bool *outNeedsCleanup = nullptr,
                                     QString *errOut = nullptr);

    /// Recursively resolves and caches VProject XRef tree (`v_xref2dwg`) for `hostPlotId` into `dwg_blob_cache/`.
    /// Uses a 120s in-memory SQL tree cache keyed by immutable `hostDwgId` and pumps non-input GUI events
    /// during cold downloads so VProject never freezes even on 40-60 XRef masterplans.
    static void resolveVProjectXrefsCached(int hostPlotId,
                                           QJsonObject &xrefMapOut,
                                           QJsonArray &xrefMetaOut,
                                           QStringList *tempFilesToCleanupOut = nullptr,
                                           quint64 knownHostDwgId = 0);

private:
    static QString defaultTempDir();
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
    static QJsonObject runDwgCore(const QJsonObject &request, int timeoutMs = 45000);
    static bool runAcCoreScript(const QString &acExe,
                                const QString &inputDwg,
                                const QString &lispCode,
                                const QString &saveAsPath,
                                int timeoutMs,
                                QString *logOut,
                                QString *errOut,
                                bool allowOverwrite = true,
                                const QString &supportDir = QString());
    static QString lispEscape(const QString &s);
    static QString encodeFileToJpegDataUrl(const QString &imagePath, int maxDimPx = 1536, int quality = 82);
    static void appendAutoZoomIssueCrops(const QString &dwgPath,
                                         const QJsonObject &args,
                                         const QJsonArray &topIssues,
                                         const QString &outputDir,
                                         const QString &filePrefix,
                                         QJsonArray &visionImages,
                                         QJsonArray &autoZoomMetaOut);
};

/// While it exists, every drawing request of this thread carries the folder limits of the tool call `args`,
/// also when the engine function in between does not know about them.
class AICORE_EXPORT AiDwgBoundaryScope
{
public:
    explicit AiDwgBoundaryScope(const QJsonObject &args);
    ~AiDwgBoundaryScope();
    AiDwgBoundaryScope(const AiDwgBoundaryScope &) = delete;
    AiDwgBoundaryScope &operator=(const AiDwgBoundaryScope &) = delete;

private:
    QJsonObject mPrevious;
};

#endif // AIDWGENGINE_H
