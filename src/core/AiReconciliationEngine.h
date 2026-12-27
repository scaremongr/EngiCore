#ifndef AIRECONCILIATIONENGINE_H
#define AIRECONCILIATIONENGINE_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

enum class AiCountingScope {
    ModelOnly = 0,
    ModelAndPaper = 1,
    ModelAndXref = 2,
    All = 3
};

struct AICORE_EXPORT AiReconcileDwgInsert {
    QString file;
    QString fileSha256;
    QString insertId;
    QString handle;
    QString name;
    QString blockName;
    QString layer;
    QString layout;
    QString space;          // "ModelSpace" | "PaperSpace"
    bool isPaperSpace = false;
    bool isXref = false;
    QString xrefName;
    QString sourceKind;     // "host" | "xref"
    QJsonObject attributes;
    double groupMultiplier = 1.0; // <= 0 triggers auto-detection from attributes
    QString unit;                 // empty = discrete block insert; "м"/"м²"/"м³" for measured polylines/hatches/IFC
    QString measurementKind = QStringLiteral("discrete"); // "discrete" | "length" | "area" | "volume"
    QString effectiveBlockName;   // resolved dynamic block name for anonymous *U... inserts
};

struct AICORE_EXPORT AiReconcileSpecSource {
    QString file;
    QString fileSha256;
    QString sheet;
    int row = 0;
    QString name;
    QString mark;
    QString code;
    QString nameRef;
    QString qtyRef;
    QString address;
    QString unit;
    double qty = 0.0;
    QString formula;
    bool hasCache = false;
    QString valueType;
    QString templateKind;
};

/// Specification positions found in the tables of a PDF document.
struct AICORE_EXPORT AiPdfSpecExtraction {
    QList<AiReconcileSpecSource> items;
    QJsonArray uncertainItems; // [{address, name, reason}]: rows whose quantity could not be read
    int specTables = 0;
};

struct AICORE_EXPORT AiReconciliationOptions {
    AiCountingScope countingScope = AiCountingScope::ModelOnly;
    bool dedupPaperSpaceDuplicates = false;
    QSet<QString> allowedUnits; // normalized lowercase; empty set => default discrete units
    QHash<QString, QString> projectDictionary; // alias key -> canonical target key
    QStringList excludeNamePatterns;
    QJsonArray inputVersions;
    QSet<QString> knownItemKeys; // normalizeKey() of names that identify items besides those of the specification
};

/// Rows read by an audit of one set of documents.
struct AiAuditedQuantities {
    QList<AiReconcileDwgInsert> inserts;
    QList<AiReconcileDwgInsert> measuredLayers; // length and area per layer
    QList<AiReconcileSpecSource> specification;
};

struct AICORE_EXPORT AiReconciliationExcludedEntry {
    QString itemKey;
    QString name;
    QString insertId;
    QString handle;
    QString space;
    QString layout;
    QString sourceKind;
    QString file;
    QString reason; // "excluded_paper_space" | "excluded_xref" | "excluded_stamp_or_frame" | "excluded_paper_duplicate" | "excluded_by_pattern"
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiReconciliationEntry {
    QString itemKey;
    QString ruleId;      // "exact_key" | "project_dictionary" | "ambiguous_candidates" | "only_in_dwg" | "only_in_spec"
    QString resultType;  // "matched" | "quantity_mismatch" | "only_in_dwg" | "only_in_spec" | "ambiguous" | "unit_mismatch"
    QString dwgItem;
    QString specItem;
    double dwgQty = 0.0;
    double specQty = 0.0;
    double delta = 0.0;
    double absDiff = 0.0;
    QString unit;
    bool unitCompatible = true;
    QJsonArray dwgSources;
    QJsonArray specSources;
    QJsonArray candidates;
    QJsonArray inputVersions;
    QString explanation;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiReconciliationResult {
    int schemaVersion = 1;
    QString rulesVersion = QStringLiteral("b03_v1");
    QString countingScope = QStringLiteral("model_only");
    QList<AiReconciliationEntry> items;
    QList<AiReconciliationExcludedEntry> excludedItems;
    QJsonArray inputVersions;

    int matchedCount = 0;
    int mismatchCount = 0;
    int onlyInDwgCount = 0;
    int onlyInSpecCount = 0;
    int ambiguousCount = 0;
    int unitMismatchCount = 0;
    int excludedCount = 0;

    QJsonObject toJson() const;
};

/// Standalone deterministic DWG <-> Excel bilateral reconciliation module (B03).
/// Independent of QtWidgets, LLM clients, or host database state.
class AICORE_EXPORT AiReconciliationEngine
{
public:
    static QString normalizeKey(const QString &raw);
    static QString normalizeUnit(const QString &unitRaw);
    /// Factor to the base unit of its kind, written to `baseOut` ("m", "m2", "m3", "kg", "W", "discrete" ...).
    /// "100 м" gives 100 and "m". An unknown unit is its own base.
    static double unitToBase(const QString &unitRaw, QString &baseOut);
    static QSet<QString> defaultDiscreteUnits();
    static bool isUnitCompatible(const QString &unitRaw, const QSet<QString> &allowedUnits);
    static QString unitDimension(const QString &unitRaw);
    static bool areUnitsDimensionCompatible(const QString &dwgUnit,
                                            const QString &specUnit,
                                            const QSet<QString> &allowedUnits);

    static AiCountingScope parseCountingScope(const QString &scopeStr);
    static QString countingScopeName(AiCountingScope scope);

    static AiReconciliationResult reconcile(const QList<AiReconcileDwgInsert> &dwgInserts,
                                            const QList<AiReconcileSpecSource> &specSources,
                                            const AiReconciliationOptions &options = AiReconciliationOptions{});

    /// `pages` is [{page_number, structured_tables}] as AiPdfDocumentReader returns it. Tables without
    /// both a name (or mark) column and a quantity column are ignored; a table without a header
    /// continues the specification of the previous page when it has the same columns.
    static AiPdfSpecExtraction specSourcesFromPdfTables(const QString &file,
                                                        const QString &fileSha256,
                                                        const QJsonArray &pages);

    /// The same for the tables of a Word document as read_document_content returns them ([[row, ...], ...]).
    static AiPdfSpecExtraction specSourcesFromWordTables(const QString &file, const QString &fileSha256, const QJsonArray &tables);

    /// Compares two specifications (PDF <-> Excel BOQ) by the same item keys, dictionary and unit
    /// dimensions as reconcile(); quantities in m/mm/km, kg/t and so on are brought to one unit.
    static QJsonObject reconcileSpecifications(const QList<AiReconcileSpecSource> &left,
                                               const QList<AiReconcileSpecSource> &right,
                                               const AiReconciliationOptions &options = AiReconciliationOptions{});

private:
    static AiPdfSpecExtraction specSourcesFromTables(const QString &file, const QString &fileSha256, const QJsonArray &pages);
};

#endif // AIRECONCILIATIONENGINE_H
