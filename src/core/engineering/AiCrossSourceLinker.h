#ifndef AICROSSSOURCELINKER_H
#define AICROSSSOURCELINKER_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

enum class AiSourceKind
{
    IfcElement = 0,
    DwgBlockInsert,
    XlsxRow,
    PdfFragment
};

AICORE_EXPORT QString aiSourceKindToString(AiSourceKind kind);

enum class AiLinkMatchMethod
{
    ExplicitKey = 0,
    DictionaryAlias,
    ConfirmedMapping,
    Unmatched
};

AICORE_EXPORT QString aiLinkMatchMethodToString(AiLinkMatchMethod method);

enum class AiLinkFreshness
{
    Current = 0,
    StaleRevision,
    AmbiguousConflict
};

AICORE_EXPORT QString aiLinkFreshnessToString(AiLinkFreshness freshness);

struct AICORE_EXPORT AiCrossSourceRecord
{
    AiSourceKind sourceKind = AiSourceKind::IfcElement;
    QString sourceId;
    QString revisionId;
    QString instanceKey;
    QString canonicalKey;
    QString displayName;
    double quantity = 1.0;
    QString unit;
    bool isXrefMirror = false;
    QString xrefOriginSourceId;
    QMap<QString, QString> attributes;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiConfirmedLinkMapping
{
    QString sourceInstanceKey;
    QString targetCanonicalKey;
    QString boundRevisionId;
    QString confirmedBy;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCrossSourceLinkConfig
{
    QMap<QString, QString> aliasDictionary;
    QList<AiConfirmedLinkMapping> confirmedMappings;
    QMap<QString, QString> expectedRevisionsBySourceId;
    double quantityTolerance = 1e-3;
};

struct AICORE_EXPORT AiQuantityExplanationItem
{
    AiSourceKind sourceKind = AiSourceKind::IfcElement;
    QString sourceId;
    QString revisionId;
    QString instanceKey;
    double quantity = 0.0;
    QString unit;
    bool includedInTotal = true;
    QString reason;
    AiLinkMatchMethod matchMethod = AiLinkMatchMethod::ExplicitKey;
    AiLinkFreshness freshness = AiLinkFreshness::Current;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCrossSourcePositionReport
{
    QString canonicalKey;
    double reconciledQuantity = 0.0;
    QString unit;
    double ifcTotal = 0.0;
    double dwgTotal = 0.0;
    double xlsxTotal = 0.0;
    double pdfTotal = 0.0;
    bool hasQuantityMismatch = false;
    bool hasStaleBinding = false;
    bool hasAmbiguity = false;
    int excludedDuplicateCount = 0;
    int excludedXrefMirrorCount = 0;
    int sourceKindCount = 0; // how many kinds of sources (IFC, DWG, XLSX, PDF) list the item
    QList<AiQuantityExplanationItem> provenance;
    QStringList warnings;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCrossSourceReconcileReport
{
    bool ok = false;
    QString errorMessage;
    int positionCount = 0;
    int staleBindingCount = 0;
    int ambiguityCount = 0;
    int mismatchCount = 0;
    int singleSourceCount = 0; // items without a second source: there was nothing to compare them with
    QList<AiCrossSourcePositionReport> positions;
    QList<AiCrossSourceRecord> unmatchedRecords;
    QStringList warnings;

    const AiCrossSourcePositionReport* findPosition(const QString& canonicalKey) const;
    QJsonObject toJson() const;
};

class AICORE_EXPORT AiCrossSourceLinker
{
public:
    static AiCrossSourceReconcileReport reconcile(const QList<AiCrossSourceRecord>& records,
                                                const AiCrossSourceLinkConfig& config = {});
};

#endif // AICROSSSOURCELINKER_H
