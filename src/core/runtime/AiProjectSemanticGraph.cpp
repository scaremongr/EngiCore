#include "AiProjectSemanticGraph.h"
#include "AiFileBoundaryPolicy.h"

#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiToolCancellation.h"
#include "documents/AiExcelWorkbookModel.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiWordDocumentModel.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiParametric3dEngine.h"
#include "engineering/AiStepExchange.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTextStream>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace {

// ============================================================================
// Scoped SQLite connection (WAL, busy timeout, safe teardown)
// ============================================================================
class ScopedGraphDb
{
public:
    explicit ScopedGraphDb(const QString &dbPath)
        : mConnName(QStringLiteral("w6_pgraph_%1")
                        .arg(QUuid::createUuid().toString(QUuid::Id128).left(14)))
    {
        const QFileInfo fi(dbPath);
        if (!fi.absolutePath().isEmpty()) {
            QDir().mkpath(fi.absolutePath());
        }
        mDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), mConnName);
        mDb.setDatabaseName(dbPath);
        mOpen = mDb.open();
        if (mOpen) {
            QSqlQuery pq(mDb);
            pq.exec(QStringLiteral("PRAGMA journal_mode=WAL;"));
            pq.exec(QStringLiteral("PRAGMA synchronous=NORMAL;"));
            pq.exec(QStringLiteral("PRAGMA busy_timeout=5000;"));
            pq.exec(QStringLiteral("PRAGMA temp_store=MEMORY;"));
        } else {
            mErr = mDb.lastError().text();
        }
    }

    ~ScopedGraphDb()
    {
        if (mDb.isOpen()) mDb.close();
        mDb = QSqlDatabase();
        QSqlDatabase::removeDatabase(mConnName);
    }

    bool isOpen() const { return mOpen; }
    QSqlDatabase &db() { return mDb; }
    QString lastError() const { return mErr; }

private:
    QString mConnName;
    QSqlDatabase mDb;
    bool mOpen = false;
    QString mErr;
};

bool ensureGraphSchema(QSqlDatabase &db, bool forceDisableFts5, bool *fts5Out, QString *errOut)
{
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS graph_meta ("
            "  key TEXT PRIMARY KEY,"
            "  value TEXT"
            ");"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }

    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS graph_documents ("
            "  doc_key TEXT PRIMARY KEY,"
            "  source_kind TEXT NOT NULL,"
            "  file_path TEXT,"
            "  host_doc_id INTEGER NOT NULL DEFAULT 0,"
            "  project_id INTEGER NOT NULL DEFAULT 0,"
            "  doc_format TEXT NOT NULL,"
            "  file_size INTEGER NOT NULL DEFAULT 0,"
            "  mtime_ms INTEGER NOT NULL DEFAULT 0,"
            "  file_version_max INTEGER NOT NULL DEFAULT 0,"
            "  sha256 TEXT NOT NULL DEFAULT '',"
            "  doc_code TEXT DEFAULT '',"
            "  doc_title TEXT DEFAULT '',"
            "  doc_stage TEXT DEFAULT '',"
            "  doc_sheet TEXT DEFAULT '',"
            "  doc_revision TEXT DEFAULT '',"
            "  status TEXT NOT NULL DEFAULT 'ok',"
            "  error_text TEXT DEFAULT '',"
            "  indexed_at_ms INTEGER NOT NULL DEFAULT 0,"
            "  parse_ms INTEGER NOT NULL DEFAULT 0"
            ");"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }

    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS graph_entities ("
            "  entity_id TEXT PRIMARY KEY,"
            "  doc_key TEXT NOT NULL,"
            "  entity_kind TEXT NOT NULL,"
            "  raw_key TEXT NOT NULL,"
            "  normalized_key TEXT NOT NULL,"
            "  display_name TEXT DEFAULT '',"
            "  text_snippet TEXT DEFAULT '',"
            "  has_quantity INTEGER NOT NULL DEFAULT 0,"
            "  quantity REAL NOT NULL DEFAULT 0,"
            "  unit TEXT DEFAULT '',"
            "  revision_tag TEXT DEFAULT '',"
            "  extra_json TEXT DEFAULT '{}',"
            "  file_path TEXT DEFAULT '',"
            "  host_doc_id INTEGER NOT NULL DEFAULT 0,"
            "  sheet_or_layout TEXT DEFAULT '',"
            "  page_number INTEGER NOT NULL DEFAULT 0,"
            "  dwg_handle TEXT DEFAULT '',"
            "  cell_ref TEXT DEFAULT '',"
            "  paragraph_id TEXT DEFAULT '',"
            "  ifc_global_id TEXT DEFAULT '',"
            "  layer_name TEXT DEFAULT '',"
            "  bbox_json TEXT DEFAULT '[]'"
            ");"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }

    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS graph_edges ("
            "  edge_id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  from_entity_id TEXT NOT NULL,"
            "  to_entity_id TEXT NOT NULL,"
            "  from_doc_key TEXT NOT NULL,"
            "  to_doc_key TEXT NOT NULL,"
            "  edge_kind TEXT NOT NULL,"
            "  link_key TEXT DEFAULT '',"
            "  confidence REAL NOT NULL DEFAULT 1.0,"
            "  evidence TEXT DEFAULT '',"
            "  is_resolved INTEGER NOT NULL DEFAULT 1"
            ");"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }

    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_ge_doc ON graph_entities(doc_key);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_ge_norm ON graph_entities(normalized_key);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_ge_kind ON graph_entities(entity_kind);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_gedge_from_doc ON graph_edges(from_doc_key);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_gedge_to_doc ON graph_edges(to_doc_key);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_gedge_from_ent ON graph_edges(from_entity_id);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_gedge_to_ent ON graph_edges(to_entity_id);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_gedge_kind ON graph_edges(edge_kind);"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_gedge_link ON graph_edges(link_key);"));

    bool hasFts5 = false;
    if (!forceDisableFts5) {
        QSqlQuery fq(db);
        if (fq.exec(QStringLiteral(
                "CREATE VIRTUAL TABLE IF NOT EXISTS graph_entities_fts USING fts5("
                "  entity_id UNINDEXED,"
                "  doc_key UNINDEXED,"
                "  entity_kind UNINDEXED,"
                "  raw_key,"
                "  normalized_key,"
                "  display_name,"
                "  text_snippet,"
                "  sheet_or_layout,"
                "  tokenize='unicode61'"
                ");"))) {
            hasFts5 = true;
        }
    }
    if (fts5Out) *fts5Out = hasFts5;
    return true;
}

bool fts5TableExists(QSqlDatabase &db)
{
    QSqlQuery q(db);
    if (!q.exec(QStringLiteral(
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='graph_entities_fts';"))) {
        return false;
    }
    return q.next();
}

QString computeFileSha256Hex(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    while (!f.atEnd()) {
        h.addData(f.read(65536));
    }
    return QString::fromLatin1(h.result().toHex());
}

QString detectFormatFromPath(const QString &filePath)
{
    const QFileInfo fi(filePath);
    const QString ext = fi.suffix().toLower();
    if (ext == QLatin1String("stp")) return QStringLiteral("step");
    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ||
        ext == QLatin1String("xlsx") || ext == QLatin1String("docx") ||
        ext == QLatin1String("pdf") || ext == QLatin1String("ifc") ||
        ext == QLatin1String("step")) {
        return ext;
    }
    if (ext == QLatin1String("json")) {
        const QString base = fi.fileName().toLower();
        if (base == QLatin1String("project_twin.json") || base.endsWith(QStringLiteral("_twin.json"))) {
            return QStringLiteral("json");
        }
    }
    return {};
}

QString normalizePathKey(const QString &filePath)
{
    const QFileInfo fi(filePath);
    const QString canon = fi.canonicalFilePath();
    QString p = canon.isEmpty() ? fi.absoluteFilePath() : canon;
    p = QDir::cleanPath(p);
#ifdef Q_OS_WIN
    p = p.toLower();
#endif
    return p;
}

QString makeEntityId(const QString &docKey, const QString &kind, int seq)
{
    const QByteArray digest = QCryptographicHash::hash(docKey.toUtf8(), QCryptographicHash::Sha1).toHex().left(10);
    return QStringLiteral("e_%1_%2_%3").arg(QString::fromLatin1(digest), kind).arg(seq);
}

QString bboxToJsonString(const QList<double> &bbox)
{
    if (bbox.isEmpty()) return QStringLiteral("[]");
    QJsonArray arr;
    for (double v : bbox) arr.append(v);
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QList<double> bboxFromJsonString(const QString &s)
{
    QList<double> out;
    if (s.isEmpty() || s == QLatin1String("[]")) return out;
    const QJsonDocument d = QJsonDocument::fromJson(s.toUtf8());
    if (!d.isArray()) return out;
    const QJsonArray arr = d.array();
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) out.append(v.toDouble());
    return out;
}

QChar foldHomoglyphChar(QChar ch)
{
    switch (ch.unicode()) {
    case 0x0410: return QLatin1Char('A'); // А
    case 0x0412: return QLatin1Char('B'); // В
    case 0x0421: return QLatin1Char('C'); // С
    case 0x0415: return QLatin1Char('E'); // Е
    case 0x0401: return QLatin1Char('E'); // Ё
    case 0x041A: return QLatin1Char('K'); // К
    case 0x041C: return QLatin1Char('M'); // М
    case 0x041D: return QLatin1Char('H'); // Н
    case 0x041E: return QLatin1Char('O'); // О
    case 0x0420: return QLatin1Char('P'); // Р
    case 0x0422: return QLatin1Char('T'); // Т
    case 0x0425: return QLatin1Char('X'); // Х
    case 0x0423: return QLatin1Char('Y'); // У
    default: return ch;
    }
}

bool isIgnoredCompactToken(const QString &normKey)
{
    static const QSet<QString> kIgnored = {
        QStringLiteral("A0"), QStringLiteral("A1"), QStringLiteral("A2"),
        QStringLiteral("A3"), QStringLiteral("A4"), QStringLiteral("A5"),
        QStringLiteral("M2"), QStringLiteral("M3"),
        QStringLiteral("2D"), QStringLiteral("3D"),
        QStringLiteral("H2O"), QStringLiteral("CO2"),
        QStringLiteral("UTF8"), QStringLiteral("ISO1"),
        QStringLiteral("V1"), QStringLiteral("V2"),
        QStringLiteral("IP54"), QStringLiteral("IP65"), QStringLiteral("IP20"),
        QStringLiteral("IP44"), QStringLiteral("IP66"), QStringLiteral("IP67"),
        QStringLiteral("AC1015"), QStringLiteral("AC1027"), QStringLiteral("AC1032"),
        QStringLiteral("DN15"), QStringLiteral("DN20"), QStringLiteral("DN25"),
        QStringLiteral("DN32"), QStringLiteral("DN40"), QStringLiteral("DN50"),
        QStringLiteral("DN80"), QStringLiteral("DN100"),
        QStringLiteral("IFC4"), QStringLiteral("IFC2X3")
    };
    return kIgnored.contains(normKey);
}

QString extractRevisionNumber(const QString &text)
{
    static const QRegularExpression re(
        QStringLiteral("(?:изм\\.?|rev\\.?|ревизия)\\s*[:№#]?\\s*(\\d{1,3})"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch m = re.match(text);
    return m.hasMatch() ? m.captured(1).trimmed() : QString();
}

double extractPowerKw(const QString &text, bool *foundOut = nullptr)
{
    static const QRegularExpression re(
        QStringLiteral("(\\d+(?:[.,]\\d+)?)\\s*(?:квт|kw)(?![\\p{L}\\p{N}])"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch m = re.match(text);
    if (!m.hasMatch()) {
        if (foundOut) *foundOut = false;
        return 0.0;
    }
    QString num = m.captured(1);
    num.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double val = num.toDouble(&ok);
    if (foundOut) *foundOut = ok;
    return ok ? val : 0.0;
}

double extractInlineQuantity(const QString &text, QString *unitOut = nullptr, bool *foundOut = nullptr)
{
    static const QRegularExpression re(
        QStringLiteral("(\\d+(?:[.,]\\d+)?)\\s*(шт\\.?|pcs|компл\\.?|к-т|м2|м3|кг|м(?![\\p{L}\\p{N}]))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch m = re.match(text);
    if (!m.hasMatch()) {
        if (foundOut) *foundOut = false;
        return 0.0;
    }
    QString num = m.captured(1);
    num.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double val = num.toDouble(&ok);
    if (foundOut) *foundOut = ok;
    if (ok && unitOut) {
        QString u = m.captured(2).trimmed();
        if (u.endsWith(QLatin1Char('.'))) u.chop(1);
        *unitOut = u;
    }
    return ok ? val : 0.0;
}

struct ExtractionContext {
    QString docKey;
    AiGraphDocumentRecord doc;
    QList<AiGraphEntity> entities;
    int nextSeq = 1;
    int maxEntities = 4000;
    QSet<QString> dedupeKeys;

    bool canAdd() const { return entities.size() < maxEntities; }

    void addEntity(AiGraphEntity e, bool dedupeByKindNormLoc = true)
    {
        if (!canAdd()) return;
        e.docKey = docKey;
        if (e.normalizedKey.isEmpty()) {
            e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(e.rawKey);
        }
        if (e.normalizedKey.isEmpty() && e.entityKind != QLatin1String("document") &&
            e.entityKind != QLatin1String("section_heading") &&
            e.entityKind != QLatin1String("remark")) {
            return;
        }
        if (dedupeByKindNormLoc) {
            const QString dk = e.entityKind + QLatin1Char('|') + e.normalizedKey + QLatin1Char('|') +
                               e.locator.sheetOrLayout + QLatin1Char('|') +
                               e.locator.cellRef + QLatin1Char('|') +
                               e.locator.dwgHandle + QLatin1Char('|') +
                               e.locator.paragraphId + QLatin1Char('|') +
                               e.locator.ifcGlobalId + QLatin1Char('|') +
                               QString::number(e.locator.pageNumber);
            if (dedupeKeys.contains(dk)) return;
            dedupeKeys.insert(dk);
        }
        e.entityId = makeEntityId(docKey, e.entityKind, nextSeq++);
        entities.append(std::move(e));
    }
};

void extractMentionsFromText(ExtractionContext &ctx,
                             const QString &text,
                             const AiGraphLocator &baseLoc,
                             const QString &defaultDisplayName = QString())
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !ctx.canAdd()) return;

    const QString snippet = trimmed.left(260);
    const QString revTag = extractRevisionNumber(trimmed);
    if (!revTag.isEmpty() && ctx.doc.docRevision.isEmpty()) {
        ctx.doc.docRevision = revTag;
    }

    bool hasPower = false;
    const double powerKw = extractPowerKw(trimmed, &hasPower);

    // 1. ESKD decimal designations: АБВГ.123456.001(-01)
    static const QRegularExpression eskdRe(
        QStringLiteral("(?<![\\p{L}\\p{N}_])([А-ЯЁA-Z]{4}\\.\\d{6}\\.\\d{3}(?:-\\d{2})?)(?![\\p{L}\\p{N}_])"));
    {
        auto it = eskdRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const QString raw = it.next().captured(1).trimmed();
            AiGraphEntity e;
            e.entityKind = QStringLiteral("eskd_code");
            e.rawKey = raw;
            e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(raw);
            e.displayName = defaultDisplayName.isEmpty() ? raw : defaultDisplayName;
            e.textSnippet = snippet;
            e.revisionTag = revTag;
            e.locator = baseLoc;
            ctx.addEntity(e);
        }
    }

    // 2. Project drawing/section codes: 123-2026-ЭОМ, 01-АР-01, 77-ЭОМ-С, etc.
    static const QRegularExpression docCodeRe(
        QStringLiteral("(?<![\\p{L}\\p{N}_./-])(\\d{1,5}(?:[-/]\\d{2,4})?[-/](?:АР|КР|КЖ|КМ|ОВ|ВК|ЭОМ|ЭМ|ЭО|СС|АК|АТХ|ТХ|ГП|ПЗ|ПОС|ПБ|НВК|ЭС|ТМ|AR|KR|KJ|KM|OV|VK|EOM)(?:[-/.][А-ЯЁA-Z0-9]{1,5})?)(?![\\p{L}\\p{N}_-])"),
        QRegularExpression::CaseInsensitiveOption);
    {
        auto it = docCodeRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const QString raw = it.next().captured(1).trimmed();
            AiGraphEntity e;
            e.entityKind = QStringLiteral("doc_code");
            e.rawKey = raw;
            e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(raw);
            e.displayName = raw;
            e.textSnippet = snippet;
            e.revisionTag = revTag;
            e.locator = baseLoc;
            ctx.addEntity(e);
            if (ctx.doc.docCode.isEmpty()) {
                ctx.doc.docCode = raw;
            }
        }
    }

    // 3. Cross-references: "см. лист 2", "см. л. 3", "см. чертеж 123-2026-ЭОМ", "see sheet 4"
    static const QRegularExpression sheetRefRe(
        QStringLiteral("(?:см\\.?|смотри|see)\\s+(?:лист|л\\.?|sheet)\\s*№?\\s*([0-9]{1,4}[А-ЯЁA-Z]?)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    {
        auto it = sheetRefRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const QString targetSheet = it.next().captured(1).trimmed();
            AiGraphEntity e;
            e.entityKind = QStringLiteral("reference");
            e.rawKey = QStringLiteral("Лист %1").arg(targetSheet);
            e.normalizedKey = QStringLiteral("SHEET:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(targetSheet));
            e.displayName = QStringLiteral("Ссылка на лист %1").arg(targetSheet);
            e.textSnippet = snippet;
            e.extra = QJsonObject{
                {QStringLiteral("ref_type"), QStringLiteral("sheet")},
                {QStringLiteral("target_ref"), targetSheet}
            };
            e.locator = baseLoc;
            ctx.addEntity(e);
        }
    }

    static const QRegularExpression docRefRe(
        QStringLiteral("(?:см\\.?|смотри|see)\\s+(?:черт(?:ё|е)ж|раздел|документ|док\\.?|dwg)?\\s*([0-9]{1,5}(?:[-/][0-9]{2,4})?[-/](?:АР|КР|КЖ|КМ|ОВ|ВК|ЭОМ|ЭМ|ЭО|СС|АК|АТХ|ТХ|ГП|ПЗ|ПОС|ПБ|НВК|ЭС|ТМ)(?:[-/.][А-ЯЁA-Z0-9]{1,5})?)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    {
        auto it = docRefRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const QString targetCode = it.next().captured(1).trimmed();
            AiGraphEntity e;
            e.entityKind = QStringLiteral("reference");
            e.rawKey = targetCode;
            e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(targetCode);
            e.displayName = QStringLiteral("Ссылка на %1").arg(targetCode);
            e.textSnippet = snippet;
            e.extra = QJsonObject{
                {QStringLiteral("ref_type"), QStringLiteral("doc_code")},
                {QStringLiteral("target_ref"), targetCode}
            };
            e.locator = baseLoc;
            ctx.addEntity(e);
        }
    }

    // 4. Coordinate axes: "Ось А", "Оси 1-4", "Axis B"
    static const QRegularExpression axisRe(
        QStringLiteral("(?:\\bось|\\bоси|\\baxis|\\bgrid)\\s+([А-ЯЁA-Z0-9]{1,3}(?:[-–/][А-ЯЁA-Z0-9]{1,3})?)"),
        QRegularExpression::CaseInsensitiveOption);
    {
        auto it = axisRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const QString ax = it.next().captured(1).trimmed();
            AiGraphEntity e;
            e.entityKind = QStringLiteral("axis");
            e.rawKey = QStringLiteral("Ось %1").arg(ax);
            e.normalizedKey = QStringLiteral("AXIS:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(ax));
            e.displayName = e.rawKey;
            e.textSnippet = snippet;
            e.locator = baseLoc;
            ctx.addEntity(e);
        }
    }

    // 5. Rooms / spaces: "Пом. 101", "Помещение 204", "Room 12"
    static const QRegularExpression roomRe(
        QStringLiteral("(?:пом\\.?|помещение|каб\\.?|room)\\s*№?\\s*([А-ЯЁA-Z0-9]{1,5}(?:[.-]\\d{1,3})?)"),
        QRegularExpression::CaseInsensitiveOption);
    {
        auto it = roomRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const QString rm = it.next().captured(1).trimmed();
            AiGraphEntity e;
            e.entityKind = QStringLiteral("room");
            e.rawKey = QStringLiteral("Пом. %1").arg(rm);
            e.normalizedKey = QStringLiteral("ROOM:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(rm));
            e.displayName = e.rawKey;
            e.textSnippet = snippet;
            e.locator = baseLoc;
            ctx.addEntity(e);
        }
    }

    // 6. Equipment / panel / system marks (hyphenated: ЩО-2, Н-101, ВРУ-1, ПВ-1; compact: П1, В2, B2, QF3, KM1)
    static const QRegularExpression hyphenMarkRe(
        QStringLiteral("(?<![\\p{L}\\p{N}_./-])([А-ЯЁA-Z]{1,4}[\\x{2010}\\x{2011}\\x{2012}\\x{2013}\\x{2014}-]\\d{1,4}[А-ЯЁA-Z]?)(?![\\p{L}\\p{N}_.-])"));
    static const QRegularExpression compactMarkRe(
        QStringLiteral("(?<![\\p{L}\\p{N}_./-])([А-ЯЁA-Z]{1,3}\\d{1,3}[А-ЯЁA-Z]?)(?![\\p{L}\\p{N}_./-])"));

    auto addEquipmentMark = [&](const QString &raw, int matchPos, int matchLen) {
        const QString norm = AiProjectSemanticGraph::normalizeEngineeringKey(raw);
        if (norm.size() < 2 || isIgnoredCompactToken(norm)) return;

        // Look in a small local window right after the mark for inline qty / power
        const QString localWin = trimmed.mid(matchPos, std::min<int>(trimmed.size() - matchPos, matchLen + 48));
        QString unit;
        bool hasQty = false;
        const double qty = extractInlineQuantity(localWin, &unit, &hasQty);
        bool localHasPower = false;
        const double localPower = extractPowerKw(localWin, &localHasPower);

        AiGraphEntity e;
        e.entityKind = QStringLiteral("equipment_mark");
        e.rawKey = raw;
        e.normalizedKey = norm;
        e.displayName = defaultDisplayName.isEmpty() ? raw : defaultDisplayName;
        e.textSnippet = snippet;
        e.hasQuantity = hasQty;
        e.quantity = qty;
        e.unit = unit;
        e.revisionTag = revTag;
        if (localHasPower || hasPower) {
            e.extra.insert(QStringLiteral("power_kw"), localHasPower ? localPower : powerKw);
        }
        e.locator = baseLoc;
        ctx.addEntity(e);
    };

    {
        auto it = hyphenMarkRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const auto m = it.next();
            addEquipmentMark(m.captured(1).trimmed(), static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedLength(1)));
        }
    }
    {
        auto it = compactMarkRe.globalMatch(trimmed);
        while (it.hasNext() && ctx.canAdd()) {
            const auto m = it.next();
            addEquipmentMark(m.captured(1).trimmed(), static_cast<int>(m.capturedStart(1)), static_cast<int>(m.capturedLength(1)));
        }
    }

    // 7. Remarks / inspection notes
    const QString lower = trimmed.toLower();
    if (lower.contains(QStringLiteral("замечание")) ||
        lower.contains(QStringLiteral("несоответствие")) ||
        lower.contains(QStringLiteral("remark:")) ||
        lower.contains(QStringLiteral("issue:"))) {
        AiGraphEntity e;
        e.entityKind = QStringLiteral("remark");
        e.rawKey = trimmed.left(80);
        e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(e.rawKey);
        e.displayName = e.rawKey;
        e.textSnippet = snippet;
        e.locator = baseLoc;
        ctx.addEntity(e);
    }
}

// ============================================================================
// Lightweight ASCII DXF fallback parser (when AiDwgCore is unavailable/fails)
// ============================================================================
bool parseAsciiDxfFallback(const QString &filePath, ExtractionContext &ctx, int hostDocId)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return false;

    QString section;
    QString curType;
    QString handle;
    QString layer;
    QString text;
    QString blockName;
    double x = 0.0, y = 0.0;
    bool hasX = false, hasY = false;
    bool inEntities = false;
    bool inLayerTable = false;
    QString curLayerName;
    QSet<QString> seenLayers;

    auto flushEntity = [&]() {
        if (!inEntities || curType.isEmpty()) return;
        AiGraphLocator loc;
        loc.filePath = filePath;
        loc.hostDocId = hostDocId;
        loc.sheetOrLayout = QStringLiteral("Model");
        loc.dwgHandle = handle;
        loc.layerName = layer;
        if (hasX && hasY) loc.bbox = {x, y, x, y};

        if ((curType == QLatin1String("TEXT") || curType == QLatin1String("MTEXT") || curType == QLatin1String("ATTRIB")) &&
            !text.trimmed().isEmpty()) {
            const QString cleanText = text.trimmed();
            // Axis layer detection
            const QString lyrUp = layer.toUpper();
            if ((lyrUp.contains(QStringLiteral("AXIS")) || lyrUp.contains(QStringLiteral("ОСЬ")) ||
                 lyrUp.contains(QStringLiteral("GRID"))) &&
                cleanText.size() <= 12) {
                AiGraphEntity ax;
                ax.entityKind = QStringLiteral("axis");
                ax.rawKey = cleanText;
                const QString stripped = cleanText.startsWith(QStringLiteral("Ось "), Qt::CaseInsensitive)
                    ? cleanText.mid(4).trimmed() : cleanText;
                ax.normalizedKey = QStringLiteral("AXIS:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(stripped));
                ax.displayName = cleanText;
                ax.textSnippet = cleanText;
                ax.locator = loc;
                ctx.addEntity(ax);
            }
            extractMentionsFromText(ctx, cleanText, loc);
        } else if (curType == QLatin1String("INSERT") && !blockName.trimmed().isEmpty()) {
            AiGraphEntity b;
            b.entityKind = QStringLiteral("block_attr");
            b.rawKey = blockName.trimmed();
            b.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(blockName);
            b.displayName = blockName.trimmed();
            b.textSnippet = QStringLiteral("INSERT %1 (%2)").arg(blockName, layer);
            b.locator = loc;
            ctx.addEntity(b);
        }
        curType.clear();
        handle.clear();
        layer.clear();
        text.clear();
        blockName.clear();
        hasX = hasY = false;
    };

    QTextStream ts(&f);
    while (!ts.atEnd() && ctx.canAdd()) {
        if (AiToolCancellation::isCancelled()) return false;
        const QString codeLine = ts.readLine().trimmed();
        if (ts.atEnd()) break;
        const QString valLine = ts.readLine().trimmed();
        bool okCode = false;
        const int code = codeLine.toInt(&okCode);
        if (!okCode) continue;

        if (code == 0) {
            flushEntity();
            if (valLine == QLatin1String("ENDSEC")) {
                inEntities = false;
                inLayerTable = false;
                section.clear();
            } else if (valLine == QLatin1String("ENDTAB")) {
                inLayerTable = false;
            } else if (inEntities) {
                curType = valLine;
            } else if (inLayerTable && valLine == QLatin1String("LAYER")) {
                curLayerName.clear();
            }
        } else if (code == 2) {
            if (valLine == QLatin1String("ENTITIES")) {
                inEntities = true;
                section = valLine;
            } else if (valLine == QLatin1String("LAYER")) {
                inLayerTable = true;
            } else if (inLayerTable && !valLine.isEmpty()) {
                curLayerName = valLine;
                if (!seenLayers.contains(curLayerName)) {
                    seenLayers.insert(curLayerName);
                    AiGraphEntity lyr;
                    lyr.entityKind = QStringLiteral("layer");
                    lyr.rawKey = curLayerName;
                    lyr.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(curLayerName);
                    lyr.displayName = curLayerName;
                    lyr.locator.filePath = filePath;
                    lyr.locator.hostDocId = hostDocId;
                    lyr.locator.layerName = curLayerName;
                    ctx.addEntity(lyr);
                }
            } else if (inEntities) {
                blockName = valLine;
            }
        } else if (inEntities) {
            if (code == 5) handle = valLine;
            else if (code == 8) layer = valLine;
            else if (code == 1 || code == 3) text += valLine;
            else if (code == 10) { x = valLine.toDouble(&hasX); }
            else if (code == 20) { y = valLine.toDouble(&hasY); }
        }
    }
    flushEntity();
    return true;
}

// ============================================================================
// Format-specific extractors
// ============================================================================
bool indexDwgOrDxfFile(const QString &filePath, ExtractionContext &ctx, int hostDocId, QString *errOut)
{
    QJsonObject args{
        {QStringLiteral("file_path"), filePath},
        {QStringLiteral("max_texts"), 600},
        {QStringLiteral("max_blocks"), 300},
        {QStringLiteral("max_inserts"), 500},
        {QStringLiteral("include_quantities"), true},
        {QStringLiteral("resolve_xrefs"), true}
    };
    const QJsonObject resp = AiDwgEngine::inspectDwg(args);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        if (filePath.endsWith(QStringLiteral(".dxf"), Qt::CaseInsensitive)) {
            if (parseAsciiDxfFallback(filePath, ctx, hostDocId)) {
                return true;
            }
        }
        if (errOut) {
            *errOut = resp.value(QStringLiteral("error")).toString(QStringLiteral("inspectDwg failed"));
        }
        return false;
    }

    const QJsonObject res = resp.value(QStringLiteral("result")).toObject();

    // 1. Layers (with entity_count for ACI recovery advisor!)
    const QJsonArray layers = res.value(QStringLiteral("layers")).toArray();
    for (const QJsonValue &lv : layers) {
        if (!ctx.canAdd()) break;
        const QJsonObject lo = lv.toObject();
        const QString name = lo.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) continue;
        AiGraphEntity e;
        e.entityKind = QStringLiteral("layer");
        e.rawKey = name;
        e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(name);
        e.displayName = name;
        e.textSnippet = QStringLiteral("Layer %1 (%2 entities)")
                            .arg(name)
                            .arg(lo.value(QStringLiteral("entity_count")).toInt());
        e.extra = QJsonObject{
            {QStringLiteral("entity_count"), lo.value(QStringLiteral("entity_count")).toInt()},
            {QStringLiteral("is_on"), lo.value(QStringLiteral("is_on")).toBool(true)},
            {QStringLiteral("is_frozen"), lo.value(QStringLiteral("is_frozen")).toBool(false)},
            {QStringLiteral("is_xref_layer"), lo.value(QStringLiteral("is_xref_layer")).toBool(false)}
        };
        e.locator.filePath = filePath;
        e.locator.hostDocId = hostDocId;
        e.locator.layerName = name;
        ctx.addEntity(e);
    }

    // 2. XRefs
    const QJsonArray xrefs = res.value(QStringLiteral("xrefs")).toArray();
    for (const QJsonValue &xv : xrefs) {
        if (!ctx.canAdd()) break;
        const QJsonObject xo = xv.toObject();
        const QString xname = xo.value(QStringLiteral("name")).toString().trimmed();
        const QString xpath = xo.value(QStringLiteral("path")).toString().trimmed();
        if (xname.isEmpty() && xpath.isEmpty()) continue;
        AiGraphEntity e;
        e.entityKind = QStringLiteral("xref");
        e.rawKey = xname.isEmpty() ? QFileInfo(xpath).completeBaseName() : xname;
        e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(e.rawKey);
        e.displayName = QStringLiteral("XRef %1").arg(e.rawKey);
        e.textSnippet = xpath;
        e.extra = QJsonObject{
            {QStringLiteral("xref_path"), xpath},
            {QStringLiteral("status"), xo.value(QStringLiteral("status")).toString()},
            {QStringLiteral("is_overlay"), xo.value(QStringLiteral("is_overlay")).toBool(false)}
        };
        e.locator.filePath = filePath;
        e.locator.hostDocId = hostDocId;
        ctx.addEntity(e);
    }

    // 3. Block inserts & attributed blocks (title block + equipment attributes)
    auto ingestBlocks = [&](const QJsonArray &arr) {
        for (const QJsonValue &bv : arr) {
            if (!ctx.canAdd()) break;
            const QJsonObject bo = bv.toObject();
            const QString bname = bo.value(QStringLiteral("name")).toString(
                bo.value(QStringLiteral("block_name")).toString()).trimmed();
            AiGraphLocator loc;
            loc.filePath = filePath;
            loc.hostDocId = hostDocId;
            loc.sheetOrLayout = bo.value(QStringLiteral("layout")).toString(QStringLiteral("Model"));
            loc.layerName = bo.value(QStringLiteral("layer")).toString();
            loc.dwgHandle = bo.value(QStringLiteral("handle")).toString();
            if (bo.contains(QStringLiteral("x")) && bo.contains(QStringLiteral("y"))) {
                const double bx = bo.value(QStringLiteral("x")).toDouble();
                const double by = bo.value(QStringLiteral("y")).toDouble();
                loc.bbox = {bx, by, bx, by};
            }

            const QJsonObject attrs = bo.value(QStringLiteral("attributes")).toObject();
            QStringList attrPairs;
            QJsonObject titleBlockFields;
            for (auto it = attrs.begin(); it != attrs.end(); ++it) {
                const QString tag = it.key().trimmed();
                const QString val = it.value().toString().trimmed();
                if (val.isEmpty()) continue;
                attrPairs << QStringLiteral("%1=%2").arg(tag, val);

                const QString tagUp = tag.toUpper();
                if (tagUp.contains(QStringLiteral("ШИФР")) || tagUp.contains(QStringLiteral("ОБОЗН")) ||
                    tagUp == QLatin1String("CODE") || tagUp == QLatin1String("DWG_NO") || tagUp == QLatin1String("DOC_CODE")) {
                    titleBlockFields.insert(QStringLiteral("code"), val);
                    if (ctx.doc.docCode.isEmpty()) ctx.doc.docCode = val;
                } else if (tagUp.contains(QStringLiteral("НАИМ")) || tagUp == QLatin1String("TITLE") || tagUp == QLatin1String("NAME")) {
                    titleBlockFields.insert(QStringLiteral("title"), val);
                    if (ctx.doc.docTitle.isEmpty()) ctx.doc.docTitle = val;
                } else if (tagUp.contains(QStringLiteral("СТАД")) || tagUp == QLatin1String("STAGE")) {
                    titleBlockFields.insert(QStringLiteral("stage"), val);
                    if (ctx.doc.docStage.isEmpty()) ctx.doc.docStage = val;
                } else if (tagUp.contains(QStringLiteral("ЛИСТ")) || tagUp == QLatin1String("SHEET")) {
                    titleBlockFields.insert(QStringLiteral("sheet"), val);
                    if (ctx.doc.docSheet.isEmpty()) ctx.doc.docSheet = val;
                } else if (tagUp.contains(QStringLiteral("ИЗМ")) || tagUp == QLatin1String("REV") || tagUp == QLatin1String("REVISION")) {
                    titleBlockFields.insert(QStringLiteral("revision"), val);
                    if (ctx.doc.docRevision.isEmpty()) ctx.doc.docRevision = val;
                }

                // Mark / position attributes directly become equipment_mark
                if (tagUp == QLatin1String("MARK") || tagUp == QLatin1String("МАРКА") ||
                    tagUp == QLatin1String("POS") || tagUp == QLatin1String("ПОЗ") ||
                    tagUp == QLatin1String("TAG")) {
                    AiGraphEntity me;
                    me.entityKind = QStringLiteral("equipment_mark");
                    me.rawKey = val;
                    me.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(val);
                    me.displayName = bname.isEmpty() ? val : QStringLiteral("%1 (%2)").arg(val, bname);
                    me.textSnippet = attrPairs.join(QStringLiteral("; ")).left(240);
                    me.extra = QJsonObject{{QStringLiteral("block_name"), bname}, {QStringLiteral("attr_tag"), tag}};
                    me.locator = loc;
                    ctx.addEntity(me);
                }

                extractMentionsFromText(ctx, val, loc, bname);
            }

            if (!titleBlockFields.isEmpty()) {
                AiGraphEntity tb;
                tb.entityKind = QStringLiteral("title_block");
                tb.rawKey = titleBlockFields.value(QStringLiteral("code")).toString(bname);
                tb.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(tb.rawKey);
                tb.displayName = titleBlockFields.value(QStringLiteral("title")).toString(tb.rawKey);
                tb.textSnippet = attrPairs.join(QStringLiteral("; ")).left(260);
                tb.revisionTag = titleBlockFields.value(QStringLiteral("revision")).toString();
                tb.extra = titleBlockFields;
                tb.locator = loc;
                ctx.addEntity(tb);
            } else if (!bname.isEmpty()) {
                AiGraphEntity be;
                be.entityKind = QStringLiteral("block_attr");
                be.rawKey = bname;
                be.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(bname);
                be.displayName = bname;
                be.textSnippet = attrPairs.join(QStringLiteral("; ")).left(240);
                be.extra = attrs;
                be.locator = loc;
                ctx.addEntity(be);
            }
        }
    };
    ingestBlocks(res.value(QStringLiteral("block_inserts")).toArray());
    ingestBlocks(res.value(QStringLiteral("attributed_blocks")).toArray());

    // 4. Texts and MultiLeaders
    auto ingestTexts = [&](const QJsonArray &arr) {
        for (const QJsonValue &tv : arr) {
            if (!ctx.canAdd()) break;
            const QJsonObject to = tv.toObject();
            const QString txt = to.value(QStringLiteral("text")).toString().trimmed();
            if (txt.isEmpty()) continue;
            AiGraphLocator loc;
            loc.filePath = filePath;
            loc.hostDocId = hostDocId;
            loc.sheetOrLayout = to.value(QStringLiteral("layout")).toString(QStringLiteral("Model"));
            loc.layerName = to.value(QStringLiteral("layer")).toString();
            loc.dwgHandle = to.value(QStringLiteral("handle")).toString();
            if (to.contains(QStringLiteral("x")) && to.contains(QStringLiteral("y"))) {
                const double tx = to.value(QStringLiteral("x")).toDouble();
                const double ty = to.value(QStringLiteral("y")).toDouble();
                loc.bbox = {tx, ty, tx, ty};
            }
            const QString lyrUp = loc.layerName.toUpper();
            if ((lyrUp.contains(QStringLiteral("AXIS")) || lyrUp.contains(QStringLiteral("ОСЬ")) ||
                 lyrUp.contains(QStringLiteral("GRID"))) &&
                txt.size() <= 12) {
                AiGraphEntity ax;
                ax.entityKind = QStringLiteral("axis");
                ax.rawKey = txt;
                const QString stripped = txt.startsWith(QStringLiteral("Ось "), Qt::CaseInsensitive)
                    ? txt.mid(4).trimmed() : txt;
                ax.normalizedKey = QStringLiteral("AXIS:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(stripped));
                ax.displayName = txt;
                ax.textSnippet = txt;
                ax.locator = loc;
                ctx.addEntity(ax);
            }
            extractMentionsFromText(ctx, txt, loc);
        }
    };
    ingestTexts(res.value(QStringLiteral("texts")).toArray());
    ingestTexts(res.value(QStringLiteral("mleaders")).toArray());

    // 5. DWG Tables
    const QJsonArray tables = res.value(QStringLiteral("tables")).toArray();
    for (const QJsonValue &tbv : tables) {
        if (!ctx.canAdd()) break;
        const QJsonObject tbo = tbv.toObject();
        AiGraphLocator loc;
        loc.filePath = filePath;
        loc.hostDocId = hostDocId;
        loc.sheetOrLayout = tbo.value(QStringLiteral("layout")).toString(QStringLiteral("Model"));
        loc.layerName = tbo.value(QStringLiteral("layer")).toString();
        loc.dwgHandle = tbo.value(QStringLiteral("handle")).toString();
        const QJsonArray rows = tbo.value(QStringLiteral("rows")).toArray();
        for (const QJsonValue &rv : rows) {
            QStringList cells;
            for (const QJsonValue &cv : rv.toArray()) {
                const QString s = cv.toString().trimmed();
                if (!s.isEmpty()) cells << s;
            }
            if (!cells.isEmpty()) {
                extractMentionsFromText(ctx, cells.join(QStringLiteral(" | ")), loc);
            }
        }
    }

    return true;
}

bool indexXlsxFile(const QString &filePath, ExtractionContext &ctx, int hostDocId, QString *errOut)
{
    AiExcelWorkbookModel wb;
    QString err;
    if (!AiExcelWorkbookModel::loadFromFile(filePath, wb, &err)) {
        if (errOut) *errOut = err.isEmpty() ? QStringLiteral("Failed to load XLSX") : err;
        return false;
    }

    // 1. Sheets
    for (const auto &sh : wb.sheets) {
        if (!ctx.canAdd()) break;
        AiGraphEntity se;
        se.entityKind = QStringLiteral("sheet");
        se.rawKey = sh.name;
        se.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(sh.name);
        se.displayName = sh.name;
        se.textSnippet = QStringLiteral("Sheet %1 (%2x%3)").arg(sh.name).arg(sh.maxRow).arg(sh.maxCol);
        se.extra = QJsonObject{
            {QStringLiteral("max_row"), sh.maxRow},
            {QStringLiteral("max_col"), sh.maxCol},
            {QStringLiteral("hidden"), sh.hidden}
        };
        se.locator.filePath = filePath;
        se.locator.hostDocId = hostDocId;
        se.locator.sheetOrLayout = sh.name;
        ctx.addEntity(se);
    }

    // 2. Defined names
    for (const auto &dn : wb.definedNames) {
        if (!ctx.canAdd()) break;
        AiGraphEntity ne;
        ne.entityKind = QStringLiteral("named_range");
        ne.rawKey = dn.name;
        ne.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(dn.name);
        ne.displayName = dn.name;
        ne.textSnippet = dn.formulaRef;
        ne.locator.filePath = filePath;
        ne.locator.hostDocId = hostDocId;
        ne.locator.sheetOrLayout = dn.localSheetName;
        ne.locator.cellRef = dn.formulaRef;
        ctx.addEntity(ne);
    }

    // 3. Structured specification / BOQ items via AiExcelProEngine::extractSpecificationItems
    AiExcelSpecExtractResult specRes;
    QString specErr;
    if (AiExcelProEngine::extractSpecificationItems(filePath, QJsonObject(), specRes, &specErr)) {
        for (const auto &item : specRes.items) {
            if (!ctx.canAdd()) break;
            const QString primaryKey = !item.mark.trimmed().isEmpty()
                ? item.mark.trimmed()
                : (!item.code.trimmed().isEmpty() ? item.code.trimmed() : item.name.trimmed());
            if (primaryKey.isEmpty()) continue;

            AiGraphLocator loc;
            loc.filePath = filePath;
            loc.hostDocId = hostDocId;
            loc.sheetOrLayout = item.sheet;
            const QString refPart = !item.nameRef.isEmpty() ? item.nameRef : item.qtyRef;
            if (!item.qtyAddress.isEmpty()) {
                loc.cellRef = item.qtyAddress;
            } else if (!refPart.isEmpty()) {
                loc.cellRef = QStringLiteral("%1!%2").arg(item.sheet, refPart);
            } else if (item.row > 0) {
                loc.cellRef = QStringLiteral("%1!A%2").arg(item.sheet).arg(item.row);
            }

            AiGraphEntity e;
            e.entityKind = QStringLiteral("spec_item");
            e.rawKey = primaryKey;
            e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(primaryKey);
            e.displayName = item.name.isEmpty() ? primaryKey : item.name;
            e.textSnippet = QStringLiteral("%1 | %2 | %3 %4")
                                .arg(item.mark, item.name)
                                .arg(item.hasReliableQty ? QString::number(item.qty) : item.qtyCachedValue, item.unit)
                                .left(260);
            e.hasQuantity = item.hasReliableQty;
            e.quantity = item.qty;
            e.unit = item.unit;
            e.extra = QJsonObject{
                {QStringLiteral("mark"), item.mark},
                {QStringLiteral("code"), item.code},
                {QStringLiteral("row"), item.row},
                {QStringLiteral("qty_address"), item.qtyAddress},
                {QStringLiteral("qty_value_type"), item.qtyValueType}
            };
            bool hasPower = false;
            const double pkw = extractPowerKw(item.name + QLatin1Char(' ') + item.mark, &hasPower);
            if (hasPower) e.extra.insert(QStringLiteral("power_kw"), pkw);
            e.locator = loc;
            ctx.addEntity(e);

            // Also index explicit code if different from mark
            if (!item.code.trimmed().isEmpty() &&
                AiProjectSemanticGraph::normalizeEngineeringKey(item.code) != e.normalizedKey) {
                extractMentionsFromText(ctx, item.code, loc, item.name);
            }
        }
    }

    // 4. Direct cell scan for any remaining marks, codes, axes, rooms, revisions, references
    for (const auto &sh : wb.sheets) {
        if (AiToolCancellation::isCancelled() || !ctx.canAdd()) break;
        // Sort cells deterministically by (row, col)
        QList<qint64> keys = sh.cells.keys();
        std::sort(keys.begin(), keys.end());
        for (qint64 k : keys) {
            if (!ctx.canAdd()) break;
            const auto &cell = sh.cells.value(k);
            const QString val = cell.cachedValue.trimmed();
            if (val.isEmpty() || val.size() < 2) continue;
            AiGraphLocator loc;
            loc.filePath = filePath;
            loc.hostDocId = hostDocId;
            loc.sheetOrLayout = sh.name;
            loc.cellRef = cell.ref.isEmpty()
                ? QStringLiteral("%1!R%2C%3").arg(sh.name).arg(cell.row).arg(cell.col)
                : QStringLiteral("%1!%2").arg(sh.name, cell.ref);
            extractMentionsFromText(ctx, val, loc);
        }
    }

    return true;
}

void walkWordBlocks(ExtractionContext &ctx,
                    const QList<AiWordBlock> &blocks,
                    const QString &filePath,
                    int hostDocId,
                    const QString &partRole)
{
    for (const auto &blk : blocks) {
        if (AiToolCancellation::isCancelled() || !ctx.canAdd()) return;
        if (blk.kind == AiWordBlock::Kind::Paragraph) {
            const QString txt = blk.paragraph.text.trimmed();
            if (txt.isEmpty()) continue;
            AiGraphLocator loc;
            loc.filePath = filePath;
            loc.hostDocId = hostDocId;
            loc.sheetOrLayout = partRole;
            loc.paragraphId = !blk.paragraph.locator.paraId.isEmpty()
                ? blk.paragraph.locator.paraId
                : (!blk.paragraph.locator.blockPath.isEmpty()
                       ? blk.paragraph.locator.blockPath
                       : QStringLiteral("p:%1").arg(blk.orderIndex));

            if (blk.paragraph.headingLevel > 0) {
                AiGraphEntity he;
                he.entityKind = QStringLiteral("section_heading");
                he.rawKey = txt.left(120);
                he.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(he.rawKey);
                he.displayName = txt.left(160);
                he.textSnippet = txt.left(260);
                he.extra = QJsonObject{{QStringLiteral("heading_level"), blk.paragraph.headingLevel}};
                he.locator = loc;
                ctx.addEntity(he);
                if (ctx.doc.docTitle.isEmpty()) ctx.doc.docTitle = txt.left(160);
            }
            extractMentionsFromText(ctx, txt, loc, blk.paragraph.parentHeadingText);
        } else if (blk.kind == AiWordBlock::Kind::Table) {
            const QString tblId = !blk.table.locator.blockPath.isEmpty()
                ? blk.table.locator.blockPath
                : QStringLiteral("t:%1").arg(blk.table.tableIndex >= 0 ? blk.table.tableIndex : blk.orderIndex);
            for (const auto &row : blk.table.rows) {
                if (!ctx.canAdd()) break;
                QStringList cellTexts;
                for (const auto &cell : row.cells) {
                    const QString ct = cell.plainText().trimmed();
                    if (!ct.isEmpty()) cellTexts << ct;
                }
                if (cellTexts.isEmpty()) continue;
                const QString joined = cellTexts.join(QStringLiteral(" | "));
                AiGraphLocator loc;
                loc.filePath = filePath;
                loc.hostDocId = hostDocId;
                loc.sheetOrLayout = partRole;
                loc.paragraphId = QStringLiteral("%1/r%2").arg(tblId).arg(row.rowIndex);
                extractMentionsFromText(ctx, joined, loc, blk.table.parentHeadingText);
            }
        } else if (blk.kind == AiWordBlock::Kind::ContentControl) {
            walkWordBlocks(ctx, blk.sdtBlocks, filePath, hostDocId, partRole);
        }
    }
}

bool indexDocxFile(const QString &filePath, ExtractionContext &ctx, int hostDocId, QString *errOut)
{
    AiWordDocumentModel doc;
    QString err;
    if (!AiWordDocumentModel::loadFromFile(filePath, doc, &err)) {
        if (errOut) *errOut = err.isEmpty() ? QStringLiteral("Failed to load DOCX") : err;
        return false;
    }
    walkWordBlocks(ctx, doc.mainBody.blocks, filePath, hostDocId, QStringLiteral("body"));
    for (const auto &h : doc.headers) {
        walkWordBlocks(ctx, h.blocks, filePath, hostDocId, QStringLiteral("header"));
    }
    for (const auto &f : doc.footers) {
        walkWordBlocks(ctx, f.blocks, filePath, hostDocId, QStringLiteral("footer"));
    }
    return true;
}

bool indexPdfFile(const QString &filePath, ExtractionContext &ctx, int hostDocId, bool enableOcr, QString *errOut)
{
    AiPdfReadRequest req;
    req.filePath = filePath;
    req.enableOcr = enableOcr;
    req.includeVisionImages = false;

    AiPdfReadResult res;
    if (!AiPdfDocumentReader::readPdf(req, res) || !res.ok) {
        if (errOut) *errOut = res.error.isEmpty() ? QStringLiteral("Failed to read PDF") : res.error;
        return false;
    }

    for (const auto &pg : res.pages) {
        if (AiToolCancellation::isCancelled() || !ctx.canAdd()) break;
        AiGraphLocator pageLoc;
        pageLoc.filePath = filePath;
        pageLoc.hostDocId = hostDocId;
        pageLoc.pageNumber = pg.pageNumber;
        pageLoc.sheetOrLayout = QStringLiteral("page:%1").arg(pg.pageNumber);

        // Title block
        if (!pg.titleBlockFields.isEmpty()) {
            AiGraphEntity tb;
            tb.entityKind = QStringLiteral("title_block");
            const QString code = pg.titleBlockFields.value(QStringLiteral("code")).toString().trimmed();
            const QString title = pg.titleBlockFields.value(QStringLiteral("title")).toString().trimmed();
            const QString sheet = pg.titleBlockFields.value(QStringLiteral("sheet")).toString().trimmed();
            const QString rev = pg.titleBlockFields.value(QStringLiteral("revision")).toString().trimmed();
            const QString stage = pg.titleBlockFields.value(QStringLiteral("stage")).toString().trimmed();

            tb.rawKey = !code.isEmpty() ? code : QStringLiteral("PDF Page %1").arg(pg.pageNumber);
            tb.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(tb.rawKey);
            tb.displayName = !title.isEmpty() ? title : tb.rawKey;
            tb.revisionTag = rev;
            tb.extra = pg.titleBlockFields;
            tb.locator = pageLoc;
            if (!pg.titleBlockRect.isEmpty()) {
                tb.locator.bbox = {pg.titleBlockRect.left(), pg.titleBlockRect.top(),
                                   pg.titleBlockRect.right(), pg.titleBlockRect.bottom()};
            }
            ctx.addEntity(tb);
            if (!code.isEmpty() && ctx.doc.docCode.isEmpty()) ctx.doc.docCode = code;
            if (!title.isEmpty() && ctx.doc.docTitle.isEmpty()) ctx.doc.docTitle = title;
            if (!stage.isEmpty() && ctx.doc.docStage.isEmpty()) ctx.doc.docStage = stage;
            if (!sheet.isEmpty() && ctx.doc.docSheet.isEmpty()) ctx.doc.docSheet = sheet;
            if (!rev.isEmpty() && ctx.doc.docRevision.isEmpty()) ctx.doc.docRevision = rev;
        }

        // Structured tables
        for (const QJsonValue &tv : pg.structuredTables) {
            const QJsonObject to = tv.toObject();
            const QJsonArray rows = to.value(QStringLiteral("rows")).toArray();
            for (const QJsonValue &rv : rows) {
                QStringList cells;
                for (const QJsonValue &cv : rv.toArray()) {
                    const QString s = cv.toString().trimmed();
                    if (!s.isEmpty()) cells << s;
                }
                if (!cells.isEmpty()) {
                    extractMentionsFromText(ctx, cells.join(QStringLiteral(" | ")), pageLoc);
                }
            }
        }

        // Positioned fragments
        if (!pg.fragments.isEmpty()) {
            for (const auto &frag : pg.fragments) {
                if (!ctx.canAdd()) break;
                AiGraphLocator fl = pageLoc;
                const QRectF r = frag.region.normalizedRect;
                if (!r.isEmpty()) {
                    fl.bbox = {r.left(), r.top(), r.right(), r.bottom()};
                }
                extractMentionsFromText(ctx, frag.text, fl);
            }
        } else if (!pg.combinedText.trimmed().isEmpty()) {
            const QStringList lines = pg.combinedText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString &ln : lines) {
                extractMentionsFromText(ctx, ln, pageLoc);
            }
        }

        // Also detect sheet number in combined text if not found in title block
        if (ctx.doc.docSheet.isEmpty()) {
            static const QRegularExpression shRe(QStringLiteral("(?:лист|sheet)\\s*№?\\s*(\\d{1,3})"),
                                                 QRegularExpression::CaseInsensitiveOption);
            const auto m = shRe.match(pg.combinedText);
            if (m.hasMatch()) ctx.doc.docSheet = m.captured(1);
        }
    }
    return true;
}

bool indexIfcFile(const QString &filePath, ExtractionContext &ctx, int hostDocId, QString *errOut)
{
    AiIfcLoadOptions opts;
    opts.fileId = QFileInfo(filePath).fileName();
    opts.shouldCancel = []() { return AiToolCancellation::isCancelled(); };
    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(filePath, opts);
    if (!idx.isOk()) {
        if (errOut) {
            *errOut = idx.diagnostics().errorMessage.isEmpty()
                ? QStringLiteral("Failed to load IFC")
                : idx.diagnostics().errorMessage;
        }
        return false;
    }

    // Storeys
    for (const auto &st : idx.storeys()) {
        if (!ctx.canAdd()) break;
        AiGraphEntity e;
        e.entityKind = QStringLiteral("ifc_storey");
        e.rawKey = st.first;
        e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(st.first);
        e.displayName = st.first;
        e.textSnippet = QStringLiteral("Storey %1 (elev=%2m)").arg(st.first).arg(st.second);
        e.extra = QJsonObject{{QStringLiteral("elevation_m"), st.second}};
        e.locator.filePath = filePath;
        e.locator.hostDocId = hostDocId;
        e.locator.sheetOrLayout = st.first;
        ctx.addEntity(e);
    }

    // Systems
    for (const auto &sys : idx.systems()) {
        if (!ctx.canAdd()) break;
        AiGraphEntity e;
        e.entityKind = QStringLiteral("ifc_system");
        e.rawKey = sys.name.isEmpty() ? sys.globalId : sys.name;
        e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(e.rawKey);
        e.displayName = e.rawKey;
        e.textSnippet = QStringLiteral("%1 (%2 members)").arg(sys.ifcClass).arg(sys.memberStepIds.size());
        e.extra = QJsonObject{
            {QStringLiteral("ifc_class"), sys.ifcClass},
            {QStringLiteral("member_count"), sys.memberStepIds.size()}
        };
        e.locator.filePath = filePath;
        e.locator.hostDocId = hostDocId;
        e.locator.ifcGlobalId = sys.globalId;
        ctx.addEntity(e);
    }

    // Elements
    for (const auto &el : idx.elements()) {
        if (AiToolCancellation::isCancelled() || !ctx.canAdd()) break;
        AiGraphLocator loc;
        loc.filePath = filePath;
        loc.hostDocId = hostDocId;
        loc.sheetOrLayout = el.storeyName;
        loc.ifcGlobalId = el.address.globalId;
        loc.bbox = {el.worldOriginMeters.x, el.worldOriginMeters.y, el.worldOriginMeters.z};

        const QString key = !el.tag.trimmed().isEmpty()
            ? el.tag.trimmed()
            : (!el.name.trimmed().isEmpty() ? el.name.trimmed() : el.address.globalId);
        AiGraphEntity e;
        e.entityKind = (el.ifcClass.compare(QStringLiteral("IfcSpace"), Qt::CaseInsensitive) == 0)
            ? QStringLiteral("room")
            : QStringLiteral("ifc_element");
        e.rawKey = key;
        e.normalizedKey = (e.entityKind == QLatin1String("room"))
            ? QStringLiteral("ROOM:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(key))
            : AiProjectSemanticGraph::normalizeEngineeringKey(key);
        e.displayName = el.name.isEmpty() ? key : el.name;
        e.textSnippet = QStringLiteral("%1 | %2 | %3 | %4")
                            .arg(el.ifcClass, el.name, el.tag, el.storeyName).left(240);
        QJsonArray sysArr;
        for (const QString &sn : el.systemNames) sysArr.append(sn);
        e.extra = QJsonObject{
            {QStringLiteral("ifc_class"), el.ifcClass},
            {QStringLiteral("storey"), el.storeyName},
            {QStringLiteral("object_type"), el.objectType},
            {QStringLiteral("systems"), sysArr}
        };
        e.locator = loc;
        ctx.addEntity(e);

        // Extract any marks/codes embedded in element name/tag/description
        const QString combined = QStringLiteral("%1 %2 %3").arg(el.name, el.tag, el.description).trimmed();
        if (!combined.isEmpty()) {
            extractMentionsFromText(ctx, combined, loc, el.ifcClass);
        }
    }
    return true;
}

bool indexStepFile(const QString &filePath, ExtractionContext &ctx, int hostDocId, QString *errOut)
{
    AiParametric3dModel model;
    AiStepInspectSummary summary;
    QString err;
    if (!AiStepExchange::importStep(filePath, model, &summary, &err)) {
        if (errOut) *errOut = err.isEmpty() ? QStringLiteral("Failed to import STEP") : err;
        return false;
    }

    if (!model.modelName.trimmed().isEmpty()) {
        ctx.doc.docTitle = model.modelName.trimmed();
        AiGraphLocator mloc;
        mloc.filePath = filePath;
        mloc.hostDocId = hostDocId;
        extractMentionsFromText(ctx, model.modelName, mloc);
    }

    for (const auto &part : model.parts) {
        if (!ctx.canAdd()) break;
        AiGraphLocator loc;
        loc.filePath = filePath;
        loc.hostDocId = hostDocId;
        loc.sheetOrLayout = model.modelName;
        loc.bbox = {part.bboxMin[0], part.bboxMin[1], part.bboxMin[2],
                    part.bboxMax[0], part.bboxMax[1], part.bboxMax[2]};

        AiGraphEntity e;
        e.entityKind = QStringLiteral("step_part");
        e.rawKey = part.name.isEmpty() ? QStringLiteral("Part") : part.name;
        e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(e.rawKey);
        e.displayName = e.rawKey;
        e.textSnippet = QStringLiteral("STEP part %1 (%2, %3 kg)")
                            .arg(e.rawKey, part.material)
                            .arg(part.massKg, 0, 'f', 3);
        e.extra = QJsonObject{
            {QStringLiteral("material"), part.material},
            {QStringLiteral("mass_kg"), part.massKg},
            {QStringLiteral("volume_mm3"), part.volumeMm3}
        };
        e.locator = loc;
        ctx.addEntity(e);

        extractMentionsFromText(ctx, part.name, loc, part.material);
    }
    return true;
}

bool indexTwinJsonFile(const QString &filePath, ExtractionContext &ctx, int hostDocId, QString *errOut)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Cannot open twin JSON");
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument jd = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !jd.isObject()) {
        if (errOut) *errOut = QStringLiteral("Invalid twin JSON: %1").arg(pe.errorString());
        return false;
    }
    const QJsonObject obj = jd.object();
    AiGraphLocator loc;
    loc.filePath = filePath;
    loc.hostDocId = hostDocId;
    loc.sheetOrLayout = QStringLiteral("twin");

    const QString projCode = obj.value(QStringLiteral("project_code")).toString(
        obj.value(QStringLiteral("code")).toString());
    if (!projCode.isEmpty()) ctx.doc.docCode = projCode;
    const QString projTitle = obj.value(QStringLiteral("project_name")).toString(
        obj.value(QStringLiteral("title")).toString());
    if (!projTitle.isEmpty()) ctx.doc.docTitle = projTitle;

    // Index axes, rooms, equipment, and linked files
    const QJsonArray axes = obj.value(QStringLiteral("axes")).toArray();
    for (const QJsonValue &av : axes) {
        const QString lbl = av.isObject() ? av.toObject().value(QStringLiteral("label")).toString() : av.toString();
        if (lbl.trimmed().isEmpty()) continue;
        AiGraphEntity e;
        e.entityKind = QStringLiteral("axis");
        e.rawKey = QStringLiteral("Ось %1").arg(lbl.trimmed());
        e.normalizedKey = QStringLiteral("AXIS:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(lbl));
        e.displayName = e.rawKey;
        e.locator = loc;
        ctx.addEntity(e);
    }
    const QJsonArray rooms = obj.value(QStringLiteral("rooms")).toArray();
    for (const QJsonValue &rv : rooms) {
        const QJsonObject ro = rv.toObject();
        const QString rid = ro.value(QStringLiteral("number")).toString(ro.value(QStringLiteral("id")).toString());
        if (rid.trimmed().isEmpty()) continue;
        AiGraphEntity e;
        e.entityKind = QStringLiteral("room");
        e.rawKey = QStringLiteral("Пом. %1").arg(rid.trimmed());
        e.normalizedKey = QStringLiteral("ROOM:%1").arg(AiProjectSemanticGraph::normalizeEngineeringKey(rid));
        e.displayName = ro.value(QStringLiteral("name")).toString(e.rawKey);
        e.locator = loc;
        ctx.addEntity(e);
    }
    const QJsonArray artifacts = obj.value(QStringLiteral("artifacts")).toArray();
    for (const QJsonValue &fv : artifacts) {
        const QString fp = fv.isObject() ? fv.toObject().value(QStringLiteral("path")).toString() : fv.toString();
        if (fp.trimmed().isEmpty()) continue;
        AiGraphEntity e;
        e.entityKind = QStringLiteral("reference");
        e.rawKey = QFileInfo(fp).fileName();
        e.normalizedKey = AiProjectSemanticGraph::normalizeEngineeringKey(QFileInfo(fp).completeBaseName());
        e.displayName = fp;
        e.extra = QJsonObject{{QStringLiteral("ref_type"), QStringLiteral("file")}, {QStringLiteral("target_ref"), fp}};
        e.locator = loc;
        ctx.addEntity(e);
    }
    // Extract marks from compact text representation
    extractMentionsFromText(ctx, QString::fromUtf8(jd.toJson(QJsonDocument::Compact)).left(8000), loc);
    return true;
}

// ============================================================================
// DB persistence & edge builder
// ============================================================================
void deleteDocumentData(QSqlDatabase &db, const QString &docKey, bool hasFts5)
{
    QSqlQuery q(db);
    if (hasFts5) {
        q.prepare(QStringLiteral("DELETE FROM graph_entities_fts WHERE doc_key = ?;"));
        q.addBindValue(docKey);
        q.exec();
    }
    q.prepare(QStringLiteral("DELETE FROM graph_entities WHERE doc_key = ?;"));
    q.addBindValue(docKey);
    q.exec();

    q.prepare(QStringLiteral("DELETE FROM graph_edges WHERE from_doc_key = ? OR to_doc_key = ?;"));
    q.addBindValue(docKey);
    q.addBindValue(docKey);
    q.exec();

    q.prepare(QStringLiteral("DELETE FROM graph_documents WHERE doc_key = ?;"));
    q.addBindValue(docKey);
    q.exec();
}

void saveDocumentAndEntities(QSqlDatabase &db,
                             const AiGraphDocumentRecord &doc,
                             const QList<AiGraphEntity> &entities,
                             bool hasFts5)
{
    deleteDocumentData(db, doc.docKey, hasFts5);

    {
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT INTO graph_documents("
            "  doc_key, source_kind, file_path, host_doc_id, project_id, doc_format,"
            "  file_size, mtime_ms, file_version_max, sha256,"
            "  doc_code, doc_title, doc_stage, doc_sheet, doc_revision,"
            "  status, error_text, indexed_at_ms, parse_ms"
            ") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);"));
        q.addBindValue(doc.docKey);
        q.addBindValue(doc.sourceKind);
        q.addBindValue(doc.filePath);
        q.addBindValue(doc.hostDocId);
        q.addBindValue(doc.projectId);
        q.addBindValue(doc.format);
        q.addBindValue(doc.fileSize);
        q.addBindValue(doc.mtimeMs);
        q.addBindValue(doc.fileVersionMax);
        q.addBindValue(doc.sha256);
        q.addBindValue(doc.docCode);
        q.addBindValue(doc.docTitle);
        q.addBindValue(doc.docStage);
        q.addBindValue(doc.docSheet);
        q.addBindValue(doc.docRevision);
        q.addBindValue(doc.status);
        q.addBindValue(doc.errorText);
        q.addBindValue(doc.indexedAtMs);
        q.addBindValue(doc.parseMs);
        q.exec();
    }

    QSqlQuery insE(db);
    insE.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO graph_entities("
        "  entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet,"
        "  has_quantity, quantity, unit, revision_tag, extra_json,"
        "  file_path, host_doc_id, sheet_or_layout, page_number, dwg_handle, cell_ref,"
        "  paragraph_id, ifc_global_id, layer_name, bbox_json"
        ") VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);"));

    QSqlQuery insFts(db);
    if (hasFts5) {
        insFts.prepare(QStringLiteral(
            "INSERT INTO graph_entities_fts("
            "  entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet, sheet_or_layout"
            ") VALUES (?,?,?,?,?,?,?,?);"));
    }

    for (const auto &e : entities) {
        insE.addBindValue(e.entityId);
        insE.addBindValue(e.docKey);
        insE.addBindValue(e.entityKind);
        insE.addBindValue(e.rawKey);
        insE.addBindValue(e.normalizedKey);
        insE.addBindValue(e.displayName);
        insE.addBindValue(e.textSnippet);
        insE.addBindValue(e.hasQuantity ? 1 : 0);
        insE.addBindValue(e.quantity);
        insE.addBindValue(e.unit);
        insE.addBindValue(e.revisionTag);
        insE.addBindValue(QString::fromUtf8(QJsonDocument(e.extra).toJson(QJsonDocument::Compact)));
        insE.addBindValue(e.locator.filePath);
        insE.addBindValue(e.locator.hostDocId);
        insE.addBindValue(e.locator.sheetOrLayout);
        insE.addBindValue(e.locator.pageNumber);
        insE.addBindValue(e.locator.dwgHandle);
        insE.addBindValue(e.locator.cellRef);
        insE.addBindValue(e.locator.paragraphId);
        insE.addBindValue(e.locator.ifcGlobalId);
        insE.addBindValue(e.locator.layerName);
        insE.addBindValue(bboxToJsonString(e.locator.bbox));
        insE.exec();

        if (hasFts5) {
            insFts.addBindValue(e.entityId);
            insFts.addBindValue(e.docKey);
            insFts.addBindValue(e.entityKind);
            insFts.addBindValue(e.rawKey);
            insFts.addBindValue(e.normalizedKey);
            insFts.addBindValue(e.displayName);
            insFts.addBindValue(e.textSnippet);
            insFts.addBindValue(e.locator.sheetOrLayout);
            insFts.exec();
        }
    }
}

AiGraphDocumentRecord readDocRow(const QSqlQuery &q)
{
    AiGraphDocumentRecord d;
    d.docKey = q.value(0).toString();
    d.sourceKind = q.value(1).toString();
    d.filePath = q.value(2).toString();
    d.hostDocId = q.value(3).toInt();
    d.projectId = q.value(4).toInt();
    d.format = q.value(5).toString();
    d.fileSize = q.value(6).toLongLong();
    d.mtimeMs = q.value(7).toLongLong();
    d.fileVersionMax = q.value(8).toInt();
    d.sha256 = q.value(9).toString();
    d.docCode = q.value(10).toString();
    d.docTitle = q.value(11).toString();
    d.docStage = q.value(12).toString();
    d.docSheet = q.value(13).toString();
    d.docRevision = q.value(14).toString();
    d.status = q.value(15).toString();
    d.errorText = q.value(16).toString();
    d.indexedAtMs = q.value(17).toLongLong();
    d.parseMs = q.value(18).toLongLong();
    return d;
}

AiGraphEntity readEntityRow(const QSqlQuery &q)
{
    AiGraphEntity e;
    e.entityId = q.value(0).toString();
    e.docKey = q.value(1).toString();
    e.entityKind = q.value(2).toString();
    e.rawKey = q.value(3).toString();
    e.normalizedKey = q.value(4).toString();
    e.displayName = q.value(5).toString();
    e.textSnippet = q.value(6).toString();
    e.hasQuantity = q.value(7).toInt() != 0;
    e.quantity = q.value(8).toDouble();
    e.unit = q.value(9).toString();
    e.revisionTag = q.value(10).toString();
    e.extra = QJsonDocument::fromJson(q.value(11).toString().toUtf8()).object();
    e.locator.filePath = q.value(12).toString();
    e.locator.hostDocId = q.value(13).toInt();
    e.locator.sheetOrLayout = q.value(14).toString();
    e.locator.pageNumber = q.value(15).toInt();
    e.locator.dwgHandle = q.value(16).toString();
    e.locator.cellRef = q.value(17).toString();
    e.locator.paragraphId = q.value(18).toString();
    e.locator.ifcGlobalId = q.value(19).toString();
    e.locator.layerName = q.value(20).toString();
    e.locator.bbox = bboxFromJsonString(q.value(21).toString());
    return e;
}

AiGraphEdge readEdgeRow(const QSqlQuery &q)
{
    AiGraphEdge ed;
    ed.fromEntityId = q.value(0).toString();
    ed.toEntityId = q.value(1).toString();
    ed.fromDocKey = q.value(2).toString();
    ed.toDocKey = q.value(3).toString();
    ed.edgeKind = q.value(4).toString();
    ed.linkKey = q.value(5).toString();
    ed.confidence = q.value(6).toDouble();
    ed.evidence = q.value(7).toString();
    ed.resolved = q.value(8).toInt() != 0;
    return ed;
}

int rebuildAllEdges(QSqlDatabase &db)
{
    QSqlQuery q(db);
    q.exec(QStringLiteral("DELETE FROM graph_edges;"));

    QHash<QString, AiGraphDocumentRecord> docsByKey;
    QHash<QString, QStringList> docsByNormCode;
    QHash<QString, QStringList> docsBySheetNorm;
    QHash<QString, QString> docByFileStemNorm;
    QHash<QString, QString> docEntityIdByDocKey;

    if (q.exec(QStringLiteral(
            "SELECT doc_key, source_kind, file_path, host_doc_id, project_id, doc_format,"
            " file_size, mtime_ms, file_version_max, sha256,"
            " doc_code, doc_title, doc_stage, doc_sheet, doc_revision,"
            " status, error_text, indexed_at_ms, parse_ms FROM graph_documents;"))) {
        while (q.next()) {
            const auto d = readDocRow(q);
            docsByKey.insert(d.docKey, d);
            if (!d.docCode.trimmed().isEmpty()) {
                docsByNormCode[AiProjectSemanticGraph::normalizeEngineeringKey(d.docCode)].append(d.docKey);
            }
            if (!d.docSheet.trimmed().isEmpty()) {
                docsBySheetNorm[AiProjectSemanticGraph::normalizeEngineeringKey(d.docSheet)].append(d.docKey);
            }
            const QString stem = QFileInfo(d.filePath).completeBaseName();
            if (!stem.isEmpty()) {
                docByFileStemNorm.insert(AiProjectSemanticGraph::normalizeEngineeringKey(stem), d.docKey);
            }
        }
    }

    QList<AiGraphEntity> allEnts;
    QHash<QString, QList<int>> byNormKey;
    QHash<QString, QList<int>> byDocKey;

    if (q.exec(QStringLiteral(
            "SELECT entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet,"
            " has_quantity, quantity, unit, revision_tag, extra_json,"
            " file_path, host_doc_id, sheet_or_layout, page_number, dwg_handle, cell_ref,"
            " paragraph_id, ifc_global_id, layer_name, bbox_json FROM graph_entities;"))) {
        while (q.next()) {
            AiGraphEntity e = readEntityRow(q);
            const int idx = allEnts.size();
            if (e.entityKind == QLatin1String("document")) {
                docEntityIdByDocKey.insert(e.docKey, e.entityId);
            }
            byDocKey[e.docKey].append(idx);
            if (!e.normalizedKey.isEmpty()) {
                byNormKey[e.normalizedKey].append(idx);
            }
            allEnts.append(std::move(e));
        }
    }

    QSet<QString> seenEdges;
    QList<AiGraphEdge> edges;

    auto addEdge = [&](const QString &fromEnt, const QString &toEnt,
                       const QString &fromDoc, const QString &toDoc,
                       const QString &kind, const QString &linkKey,
                       double conf, const QString &ev, bool resolved) {
        const QString ek = fromEnt + QLatin1Char('|') + toEnt + QLatin1Char('|') +
                           kind + QLatin1Char('|') + linkKey;
        if (seenEdges.contains(ek)) return;
        seenEdges.insert(ek);
        AiGraphEdge ed;
        ed.fromEntityId = fromEnt.isNull() ? QStringLiteral("") : fromEnt;
        ed.toEntityId = toEnt.isNull() ? QStringLiteral("") : toEnt;
        ed.fromDocKey = fromDoc.isNull() ? QStringLiteral("") : fromDoc;
        ed.toDocKey = toDoc.isNull() ? QStringLiteral("") : toDoc;
        ed.edgeKind = kind;
        ed.linkKey = linkKey.isNull() ? QStringLiteral("") : linkKey;
        ed.confidence = conf;
        ed.evidence = ev.isNull() ? QStringLiteral("") : ev;
        ed.resolved = resolved;
        edges.append(std::move(ed));
    };

    // 1. Cross-document entity links (quantifies_in_spec, defines, references)
    for (auto it = byNormKey.constBegin(); it != byNormKey.constEnd(); ++it) {
        const QString &normKey = it.key();
        const QList<int> &idxs = it.value();
        if (idxs.size() < 2) continue;

        // Partition by role across distinct documents
        QList<int> specIdxs;
        QList<int> defIdxs;
        QList<int> refIdxs;
        for (int idx : idxs) {
            const auto &e = allEnts[idx];
            if (e.entityKind == QLatin1String("layer") || e.entityKind == QLatin1String("sheet") ||
                e.entityKind == QLatin1String("section_heading") || e.entityKind == QLatin1String("remark")) {
                continue;
            }
            if (e.entityKind == QLatin1String("spec_item")) {
                specIdxs.append(idx);
            } else if (e.entityKind == QLatin1String("reference")) {
                refIdxs.append(idx);
            } else if (e.entityKind == QLatin1String("equipment_mark") ||
                       e.entityKind == QLatin1String("eskd_code") ||
                       e.entityKind == QLatin1String("doc_code") ||
                       e.entityKind == QLatin1String("title_block") ||
                       e.entityKind == QLatin1String("ifc_element") ||
                       e.entityKind == QLatin1String("step_part")) {
                defIdxs.append(idx);
            }
        }

        // quantifies_in_spec: spec_item -> cross-doc defining/mentioning entities
        for (int sIdx : specIdxs) {
            const auto &se = allEnts[sIdx];
            for (int dIdx : defIdxs) {
                const auto &de = allEnts[dIdx];
                if (se.docKey == de.docKey) continue;
                addEdge(se.entityId, de.entityId, se.docKey, de.docKey,
                        QStringLiteral("quantifies_in_spec"), normKey, 0.95,
                        QStringLiteral("Spec item %1 matches %2").arg(se.rawKey, de.rawKey), true);
            }
        }

        // Cross-doc defines / references among equipment/code/title_block/ifc/step entities
        if (defIdxs.size() >= 2) {
            // Pick canonical definer (prefer dwg/dxf/ifc/step/title_block)
            int anchor = defIdxs.first();
            for (int dIdx : defIdxs) {
                const QString fmt = docsByKey.value(allEnts[dIdx].docKey).format;
                if (allEnts[dIdx].entityKind == QLatin1String("title_block") ||
                    fmt == QLatin1String("dwg") || fmt == QLatin1String("dxf") ||
                    fmt == QLatin1String("ifc") || fmt == QLatin1String("step")) {
                    anchor = dIdx;
                    break;
                }
            }
            const auto &ae = allEnts[anchor];
            for (int dIdx : defIdxs) {
                if (dIdx == anchor) continue;
                const auto &oe = allEnts[dIdx];
                if (ae.docKey == oe.docKey) continue;
                addEdge(ae.entityId, oe.entityId, ae.docKey, oe.docKey,
                        QStringLiteral("defines"), normKey, 0.90,
                        QStringLiteral("Shared key %1").arg(ae.rawKey), true);
                addEdge(oe.entityId, ae.entityId, oe.docKey, ae.docKey,
                        QStringLiteral("references"), normKey, 0.90,
                        QStringLiteral("References %1").arg(ae.rawKey), true);
            }
        }
    }

    // 2. Explicit references ("см. лист X", "см. <code >", twin file refs) & XRefs
    for (const auto &e : allEnts) {
        if (e.entityKind == QLatin1String("xref")) {
            const QString xpath = e.extra.value(QStringLiteral("xref_path")).toString();
            const QString stem = QFileInfo(xpath.isEmpty() ? e.rawKey : xpath).completeBaseName();
            const QString normStem = AiProjectSemanticGraph::normalizeEngineeringKey(stem);
            const QString targetDoc = docByFileStemNorm.value(normStem);
            if (!targetDoc.isEmpty() && targetDoc != e.docKey) {
                addEdge(e.entityId, docEntityIdByDocKey.value(targetDoc, targetDoc),
                        e.docKey, targetDoc, QStringLiteral("xref_depends_on"), normStem,
                        1.0, QStringLiteral("XRef %1").arg(xpath), true);
            } else {
                addEdge(e.entityId, QString(), e.docKey, QString(),
                        QStringLiteral("xref_depends_on"), normStem,
                        1.0, QStringLiteral("Unresolved XRef %1").arg(xpath.isEmpty() ? e.rawKey : xpath), false);
            }
        } else if (e.entityKind == QLatin1String("reference")) {
            const QString refType = e.extra.value(QStringLiteral("ref_type")).toString();
            const QString targetRef = e.extra.value(QStringLiteral("target_ref")).toString();
            bool resolved = false;
            if (refType == QLatin1String("sheet")) {
                const QString sheetNorm = AiProjectSemanticGraph::normalizeEngineeringKey(targetRef);
                const QStringList targets = docsBySheetNorm.value(sheetNorm);
                for (const QString &td : targets) {
                    if (td == e.docKey) continue;
                    addEdge(e.entityId, docEntityIdByDocKey.value(td, td),
                            e.docKey, td, QStringLiteral("references"), e.normalizedKey,
                            0.9, QStringLiteral("Sheet reference %1").arg(targetRef), true);
                    resolved = true;
                }
            } else if (refType == QLatin1String("doc_code")) {
                const QString codeNorm = AiProjectSemanticGraph::normalizeEngineeringKey(targetRef);
                const QStringList targets = docsByNormCode.value(codeNorm);
                for (const QString &td : targets) {
                    if (td == e.docKey) continue;
                    addEdge(e.entityId, docEntityIdByDocKey.value(td, td),
                            e.docKey, td, QStringLiteral("references"), codeNorm,
                            0.95, QStringLiteral("Doc code reference %1").arg(targetRef), true);
                    resolved = true;
                }
                if (!resolved) {
                    // Fallback: check if any doc has a doc_code entity matching codeNorm
                    for (int idx : byNormKey.value(codeNorm)) {
                        const auto &te = allEnts[idx];
                        if (te.docKey == e.docKey || te.entityKind == QLatin1String("reference")) continue;
                        addEdge(e.entityId, te.entityId, e.docKey, te.docKey,
                                QStringLiteral("references"), codeNorm,
                                0.85, QStringLiteral("Code match %1").arg(targetRef), true);
                        resolved = true;
                    }
                }
            } else if (refType == QLatin1String("file")) {
                const QString stemNorm = AiProjectSemanticGraph::normalizeEngineeringKey(QFileInfo(targetRef).completeBaseName());
                const QString td = docByFileStemNorm.value(stemNorm);
                if (!td.isEmpty() && td != e.docKey) {
                    addEdge(e.entityId, docEntityIdByDocKey.value(td, td),
                            e.docKey, td, QStringLiteral("references"), stemNorm,
                            0.95, QStringLiteral("Twin artifact %1").arg(targetRef), true);
                    resolved = true;
                }
            }
            if (!resolved) {
                addEdge(e.entityId, QString(), e.docKey, QString(),
                        QStringLiteral("references"), e.normalizedKey,
                        0.8, QStringLiteral("Unresolved reference: %1").arg(e.rawKey), false);
            }
        }
    }

    // 3. located_on_axis_or_room: within same document & same paragraph/layout/snippet
    for (auto it = byDocKey.constBegin(); it != byDocKey.constEnd(); ++it) {
        const QList<int> &docIdxs = it.value();
        QList<int> locAnchors; // axes & rooms
        QList<int> eqs;
        for (int idx : docIdxs) {
            const auto &e = allEnts[idx];
            if (e.entityKind == QLatin1String("axis") || e.entityKind == QLatin1String("room")) {
                locAnchors.append(idx);
            } else if (e.entityKind == QLatin1String("equipment_mark") || e.entityKind == QLatin1String("ifc_element")) {
                eqs.append(idx);
            }
        }
        for (int eqIdx : eqs) {
            const auto &eq = allEnts[eqIdx];
            for (int aIdx : locAnchors) {
                const auto &ax = allEnts[aIdx];
                const bool samePara = !eq.locator.paragraphId.isEmpty() && eq.locator.paragraphId == ax.locator.paragraphId;
                const bool sameHandle = !eq.locator.dwgHandle.isEmpty() && eq.locator.dwgHandle == ax.locator.dwgHandle;
                const bool sameLayout = !eq.locator.sheetOrLayout.isEmpty() && eq.locator.sheetOrLayout == ax.locator.sheetOrLayout &&
                                        !eq.textSnippet.isEmpty() && eq.textSnippet == ax.textSnippet;
                if (samePara || sameHandle || sameLayout) {
                    addEdge(eq.entityId, ax.entityId, eq.docKey, ax.docKey,
                            QStringLiteral("located_on_axis_or_room"), ax.normalizedKey,
                            0.85, QStringLiteral("%1 -> %2").arg(eq.rawKey, ax.rawKey), true);
                }
            }
        }
    }

    // 4. supersedes_rev: documents sharing same normalized doc_code (+ sheet) with different revision numbers
    for (auto it = docsByNormCode.constBegin(); it != docsByNormCode.constEnd(); ++it) {
        const QStringList &dkeys = it.value();
        if (dkeys.size() < 2) continue;
        for (int i = 0; i < dkeys.size(); ++i) {
            for (int j = i + 1; j < dkeys.size(); ++j) {
                const auto &da = docsByKey[dkeys[i]];
                const auto &dbRec = docsByKey[dkeys[j]];
                if (da.docRevision.isEmpty() || dbRec.docRevision.isEmpty() || da.docRevision == dbRec.docRevision) continue;
                bool okA = false, okB = false;
                const int revA = da.docRevision.toInt(&okA);
                const int revB = dbRec.docRevision.toInt(&okB);
                if (okA && okB && revA != revB) {
                    const auto &newer = (revA > revB) ? da : dbRec;
                    const auto &older = (revA > revB) ? dbRec : da;
                    addEdge(docEntityIdByDocKey.value(newer.docKey, newer.docKey),
                            docEntityIdByDocKey.value(older.docKey, older.docKey),
                            newer.docKey, older.docKey,
                            QStringLiteral("supersedes_rev"), it.key(), 0.9,
                            QStringLiteral("Rev %1 supersedes Rev %2").arg(newer.docRevision, older.docRevision), true);
                }
            }
        }
    }

    QSqlQuery ins(db);
    ins.prepare(QStringLiteral(
        "INSERT INTO graph_edges("
        "  from_entity_id, to_entity_id, from_doc_key, to_doc_key,"
        "  edge_kind, link_key, confidence, evidence, is_resolved"
        ") VALUES (?,?,?,?,?,?,?,?,?);"));
    for (const auto &ed : edges) {
        ins.addBindValue(ed.fromEntityId);
        ins.addBindValue(ed.toEntityId);
        ins.addBindValue(ed.fromDocKey);
        ins.addBindValue(ed.toDocKey);
        ins.addBindValue(ed.edgeKind);
        ins.addBindValue(ed.linkKey);
        ins.addBindValue(ed.confidence);
        ins.addBindValue(ed.evidence);
        ins.addBindValue(ed.resolved ? 1 : 0);
        ins.exec();
    }
    return edges.size();
}

int countTableRows(QSqlDatabase &db, const QString &tableName)
{
    QSqlQuery q(db);
    if (q.exec(QStringLiteral("SELECT COUNT(*) FROM %1;").arg(tableName)) && q.next()) {
        return q.value(0).toInt();
    }
    return 0;
}

QStringList extractSearchTokens(const QString &queryText)
{
    static const QRegularExpression tokRe(QStringLiteral("[\\p{L}\\p{N}_.-]+"));
    QStringList out;
    auto it = tokRe.globalMatch(queryText);
    while (it.hasNext()) {
        const QString t = it.next().captured(0).trimmed();
        if (!t.isEmpty() && !out.contains(t, Qt::CaseInsensitive)) out.append(t);
    }
    return out;
}

} // namespace

// ============================================================================
// JSON serialization
// ============================================================================
QJsonObject AiGraphLocator::toJson() const
{
    QJsonObject o;
    if (!filePath.isEmpty()) o.insert(QStringLiteral("file_path"), filePath);
    if (hostDocId > 0) o.insert(QStringLiteral("doc_id"), hostDocId);
    if (!sheetOrLayout.isEmpty()) o.insert(QStringLiteral("sheet_or_layout"), sheetOrLayout);
    if (pageNumber > 0) o.insert(QStringLiteral("page"), pageNumber);
    if (!dwgHandle.isEmpty()) o.insert(QStringLiteral("dwg_handle"), dwgHandle);
    if (!cellRef.isEmpty()) o.insert(QStringLiteral("cell_ref"), cellRef);
    if (!paragraphId.isEmpty()) o.insert(QStringLiteral("paragraph_id"), paragraphId);
    if (!ifcGlobalId.isEmpty()) o.insert(QStringLiteral("ifc_global_id"), ifcGlobalId);
    if (!layerName.isEmpty()) o.insert(QStringLiteral("layer"), layerName);
    if (!bbox.isEmpty()) {
        QJsonArray b;
        for (double v : bbox) b.append(v);
        o.insert(QStringLiteral("bbox"), b);
    }
    return o;
}

AiGraphLocator AiGraphLocator::fromJson(const QJsonObject &obj)
{
    AiGraphLocator l;
    l.filePath = obj.value(QStringLiteral("file_path")).toString();
    l.hostDocId = obj.value(QStringLiteral("doc_id")).toInt();
    l.sheetOrLayout = obj.value(QStringLiteral("sheet_or_layout")).toString();
    l.pageNumber = obj.value(QStringLiteral("page")).toInt();
    l.dwgHandle = obj.value(QStringLiteral("dwg_handle")).toString();
    l.cellRef = obj.value(QStringLiteral("cell_ref")).toString();
    l.paragraphId = obj.value(QStringLiteral("paragraph_id")).toString();
    l.ifcGlobalId = obj.value(QStringLiteral("ifc_global_id")).toString();
    l.layerName = obj.value(QStringLiteral("layer")).toString();
    for (const QJsonValue &v : obj.value(QStringLiteral("bbox")).toArray()) {
        l.bbox.append(v.toDouble());
    }
    return l;
}

QString AiGraphLocator::humanLabel() const
{
    QStringList parts;
    if (!filePath.isEmpty()) parts << QFileInfo(filePath).fileName();
    else if (hostDocId > 0) parts << QStringLiteral("doc#%1").arg(hostDocId);
    if (!cellRef.isEmpty()) parts << cellRef;
    else if (!dwgHandle.isEmpty()) parts << QStringLiteral("%1#%2").arg(sheetOrLayout.isEmpty() ? QStringLiteral("Model") : sheetOrLayout, dwgHandle);
    else if (!paragraphId.isEmpty()) parts << QStringLiteral("para:%1").arg(paragraphId);
    else if (!ifcGlobalId.isEmpty()) parts << QStringLiteral("IFC:%1").arg(ifcGlobalId);
    else if (pageNumber > 0) parts << QStringLiteral("p.%1").arg(pageNumber);
    else if (!sheetOrLayout.isEmpty()) parts << sheetOrLayout;
    return parts.join(QStringLiteral(" · "));
}

QJsonObject AiGraphEntity::toJson() const
{
    QJsonObject o{
        {QStringLiteral("entity_id"), entityId},
        {QStringLiteral("doc_key"), docKey},
        {QStringLiteral("kind"), entityKind},
        {QStringLiteral("raw_key"), rawKey},
        {QStringLiteral("normalized_key"), normalizedKey},
        {QStringLiteral("display_name"), displayName},
        {QStringLiteral("snippet"), textSnippet},
        {QStringLiteral("locator"), locator.toJson()}
    };
    if (hasQuantity) {
        o.insert(QStringLiteral("quantity"), quantity);
        if (!unit.isEmpty()) o.insert(QStringLiteral("unit"), unit);
    }
    if (!revisionTag.isEmpty()) o.insert(QStringLiteral("revision"), revisionTag);
    if (!extra.isEmpty()) o.insert(QStringLiteral("extra"), extra);
    return o;
}

QJsonObject AiGraphEdge::toJson() const
{
    return QJsonObject{
        {QStringLiteral("from_entity_id"), fromEntityId},
        {QStringLiteral("to_entity_id"), toEntityId},
        {QStringLiteral("from_doc_key"), fromDocKey},
        {QStringLiteral("to_doc_key"), toDocKey},
        {QStringLiteral("kind"), edgeKind},
        {QStringLiteral("link_key"), linkKey},
        {QStringLiteral("confidence"), confidence},
        {QStringLiteral("evidence"), evidence},
        {QStringLiteral("resolved"), resolved}
    };
}

QJsonObject AiGraphDocumentRecord::toJson() const
{
    return QJsonObject{
        {QStringLiteral("doc_key"), docKey},
        {QStringLiteral("source_kind"), sourceKind},
        {QStringLiteral("file_path"), filePath},
        {QStringLiteral("host_doc_id"), hostDocId},
        {QStringLiteral("project_id"), projectId},
        {QStringLiteral("format"), format},
        {QStringLiteral("file_size"), fileSize},
        {QStringLiteral("mtime_ms"), mtimeMs},
        {QStringLiteral("file_version_max"), fileVersionMax},
        {QStringLiteral("sha256"), sha256},
        {QStringLiteral("code"), docCode},
        {QStringLiteral("title"), docTitle},
        {QStringLiteral("stage"), docStage},
        {QStringLiteral("sheet"), docSheet},
        {QStringLiteral("revision"), docRevision},
        {QStringLiteral("status"), status},
        {QStringLiteral("error"), errorText},
        {QStringLiteral("indexed_at_ms"), indexedAtMs},
        {QStringLiteral("parse_ms"), parseMs}
    };
}

QJsonObject AiProjectGraphIndexStats::toJson() const
{
    QJsonArray upd, rem, warn;
    for (const QString &s : updatedDocKeys) upd.append(s);
    for (const QString &s : removedDocKeys) rem.append(s);
    for (const QString &s : warnings) warn.append(s);
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("used_fts5"), usedFts5},
        {QStringLiteral("limit_hit"), limitHit},
        {QStringLiteral("total_documents"), totalDocuments},
        {QStringLiteral("parsed_documents"), parsedDocuments},
        {QStringLiteral("skipped_unchanged_documents"), skippedUnchangedDocuments},
        {QStringLiteral("removed_documents"), removedDocuments},
        {QStringLiteral("failed_documents"), failedDocuments},
        {QStringLiteral("total_entities"), totalEntities},
        {QStringLiteral("total_edges"), totalEdges},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("updated_doc_keys"), upd},
        {QStringLiteral("removed_doc_keys"), rem},
        {QStringLiteral("warnings"), warn},
        {QStringLiteral("error"), error}
    };
}

// ============================================================================
// AiProjectSemanticGraph implementation
// ============================================================================
AiProjectSemanticGraph::AiProjectSemanticGraph(const QString &dbPath)
    : mDbPath(dbPath)
{
}

bool AiProjectSemanticGraph::ensureInitialized(bool forceDisableFts5,
                                               bool *fts5AvailableOut,
                                               QString *errOut) const
{
    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) {
        if (errOut) *errOut = conn.lastError();
        return false;
    }
    return ensureGraphSchema(conn.db(), forceDisableFts5, fts5AvailableOut, errOut);
}

QString AiProjectSemanticGraph::normalizeEngineeringKey(const QString &raw)
{
    QString s = raw.trimmed();
    if (s.isEmpty()) return {};

    QString out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (QChar ch : s) {
        const ushort u = ch.unicode();
        if (u == 0x2010 || u == 0x2011 || u == 0x2012 || u == 0x2013 || u == 0x2014 || u == 0x2212) {
            ch = QLatin1Char('-');
        }
        if (ch.isSpace()) {
            if (!out.isEmpty() && !prevSpace) {
                out.append(QLatin1Char(' '));
                prevSpace = true;
            }
            continue;
        }
        prevSpace = false;
        const QChar up = ch.toUpper();
        out.append(foldHomoglyphChar(up));
    }
    while (out.endsWith(QLatin1Char(' '))) out.chop(1);
    // Remove whitespace immediately around hyphens and dots
    out.replace(QStringLiteral(" -"), QStringLiteral("-"));
    out.replace(QStringLiteral("- "), QStringLiteral("-"));
    out.replace(QStringLiteral(" ."), QStringLiteral("."));
    out.replace(QStringLiteral(". "), QStringLiteral("."));
    return out;
}

QString AiProjectSemanticGraph::canonicalDocKeyForFile(const QString &filePath)
{
    return normalizePathKey(filePath);
}

QString AiProjectSemanticGraph::canonicalDocKeyForHostDoc(int hostDocId)
{
    return QStringLiteral("host_doc:%1").arg(hostDocId);
}

QString AiProjectSemanticGraph::defaultDbPathForProjectRoot(const QString &projectRoot)
{
    return QDir(projectRoot).filePath(QStringLiteral(".aicore/project_graph.sqlite"));
}

AiProjectGraphIndexStats AiProjectSemanticGraph::indexDirectory(const QString &rootDir,
                                                                const AiProjectGraphIndexOptions &opts)
{
    AiProjectGraphIndexStats stats;
    const QFileInfo rootInfo(rootDir);
    if (!rootInfo.exists() || !rootInfo.isDir()) {
        stats.error = QStringLiteral("Project directory does not exist: %1").arg(rootDir);
        return stats;
    }

    QStringList discovered;
    const QString dbCanon = normalizePathKey(mDbPath);
    // walkTree() does not follow links and junctions out of the project folder.
    AiFileBoundaryPolicy::walkTree(rootInfo.absoluteFilePath(), QDir::Files | QDir::NoDotAndDotDot | QDir::Readable, [&](const QFileInfo &fi) {
        if (AiToolCancellation::isCancelled()) {
            stats.cancelled = true;
            stats.error = QStringLiteral("Indexing cancelled.");
            return false;
        }
        const QString fp = fi.absoluteFilePath();
        const QString name = fi.fileName();
        if (name.startsWith(QStringLiteral("~$")) || name.startsWith(QLatin1Char('.'))) return true;
        const QString norm = normalizePathKey(fp);
        if (norm == dbCanon) return true;
        if (norm.contains(QStringLiteral("/.git/")) ||
            norm.contains(QStringLiteral("/.aicore/")) ||
            norm.contains(QStringLiteral("/node_modules/"))) {
            return true;
        }
        const QString fmt = detectFormatFromPath(fp);
        if (fmt.isEmpty()) return true;
        if (!opts.allowedExtensions.isEmpty() &&
            !opts.allowedExtensions.contains(fmt, Qt::CaseInsensitive) &&
            !opts.allowedExtensions.contains(fi.suffix().toLower(), Qt::CaseInsensitive)) {
            return true;
        }
        discovered.append(fp);
        if (opts.maxFiles > 0 && discovered.size() >= opts.maxFiles) {
            stats.limitHit = true;
            stats.warnings.append(QStringLiteral("Reached maxFiles limit (%1)").arg(opts.maxFiles));
            return false;
        }
        return true;
    });
    if (stats.cancelled) return stats;
    discovered.sort(Qt::CaseInsensitive);
    return indexFiles(discovered, opts, /*pruneMissing=*/opts.onlyFiles.isEmpty());
}

AiProjectGraphIndexStats AiProjectSemanticGraph::indexFiles(const QStringList &filePaths,
                                                            const AiProjectGraphIndexOptions &opts,
                                                            bool pruneMissing)
{
    QElapsedTimer totalTimer;
    totalTimer.start();

    AiProjectGraphIndexStats stats;
    if (AiToolCancellation::isCancelled()) {
        stats.cancelled = true;
        stats.error = QStringLiteral("Indexing cancelled.");
        return stats;
    }

    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) {
        stats.error = conn.lastError();
        return stats;
    }
    QString schemaErr;
    bool hasFts5 = false;
    if (!ensureGraphSchema(conn.db(), opts.forceDisableFts5, &hasFts5, &schemaErr)) {
        stats.error = schemaErr;
        return stats;
    }
    stats.usedFts5 = hasFts5;

    // Load existing local document cache metadata
    QHash<QString, AiGraphDocumentRecord> existingDocs;
    {
        QSqlQuery q(conn.db());
        if (q.exec(QStringLiteral(
                "SELECT doc_key, source_kind, file_path, host_doc_id, project_id, doc_format,"
                " file_size, mtime_ms, file_version_max, sha256,"
                " doc_code, doc_title, doc_stage, doc_sheet, doc_revision,"
                " status, error_text, indexed_at_ms, parse_ms FROM graph_documents;"))) {
            while (q.next()) {
                const auto d = readDocRow(q);
                existingDocs.insert(d.docKey, d);
            }
        }
    }

    QSet<QString> onlySet;
    for (const QString &of : opts.onlyFiles) {
        onlySet.insert(canonicalDocKeyForFile(of));
    }

    QSet<QString> seenDocKeys;
    bool anyGraphMutated = false;

    conn.db().transaction();

    for (const QString &rawPath : filePaths) {
        if (AiToolCancellation::isCancelled()) {
            stats.cancelled = true;
            stats.error = QStringLiteral("Indexing cancelled.");
            break;
        }
        if (opts.maxElapsedMs > 0 && totalTimer.elapsed() > opts.maxElapsedMs) {
            stats.limitHit = true;
            stats.warnings.append(QStringLiteral("Reached maxElapsedMs limit (%1 ms)").arg(opts.maxElapsedMs));
            break;
        }

        const QFileInfo fi(rawPath);
        if (!fi.exists() || !fi.isFile()) continue;
        const QString fmt = detectFormatFromPath(rawPath);
        if (fmt.isEmpty()) continue;

        const QString docKey = canonicalDocKeyForFile(rawPath);
        seenDocKeys.insert(docKey);

        if (!onlySet.isEmpty() && !onlySet.contains(docKey)) {
            if (existingDocs.contains(docKey)) {
                stats.skippedUnchangedDocuments++;
            }
            continue;
        }

        if (opts.maxFileBytes > 0 && fi.size() > opts.maxFileBytes) {
            stats.warnings.append(QStringLiteral("Skipped oversized file (%1 bytes): %2").arg(fi.size()).arg(rawPath));
            continue;
        }

        const qint64 fsize = fi.size();
        const qint64 fmtime = fi.lastModified().toMSecsSinceEpoch();

        if (existingDocs.contains(docKey)) {
            const auto &prev = existingDocs[docKey];
            if (prev.status == QLatin1String("ok") &&
                prev.fileSize == fsize &&
                prev.mtimeMs == fmtime &&
                !prev.sha256.isEmpty()) {
                stats.skippedUnchangedDocuments++;
                continue;
            }
            // mtime changed — check SHA256 before reparsing
            const QString sha = computeFileSha256Hex(fi.absoluteFilePath());
            if (prev.status == QLatin1String("ok") && !sha.isEmpty() && sha == prev.sha256) {
                QSqlQuery uq(conn.db());
                uq.prepare(QStringLiteral("UPDATE graph_documents SET mtime_ms = ?, file_size = ? WHERE doc_key = ?;"));
                uq.addBindValue(fmtime);
                uq.addBindValue(fsize);
                uq.addBindValue(docKey);
                uq.exec();
                stats.skippedUnchangedDocuments++;
                continue;
            }
        }

        QElapsedTimer parseTimer;
        parseTimer.start();

        ExtractionContext ctx;
        ctx.docKey = docKey;
        ctx.maxEntities = opts.maxEntitiesPerFile;
        ctx.doc.docKey = docKey;
        ctx.doc.sourceKind = QStringLiteral("local_file");
        ctx.doc.filePath = fi.absoluteFilePath();
        ctx.doc.format = fmt;
        ctx.doc.fileSize = fsize;
        ctx.doc.mtimeMs = fmtime;
        ctx.doc.sha256 = computeFileSha256Hex(fi.absoluteFilePath());
        ctx.doc.indexedAtMs = QDateTime::currentMSecsSinceEpoch();

        // Root document entity
        {
            AiGraphEntity docEnt;
            docEnt.entityKind = QStringLiteral("document");
            docEnt.rawKey = fi.fileName();
            docEnt.normalizedKey = normalizeEngineeringKey(fi.completeBaseName());
            docEnt.displayName = fi.fileName();
            docEnt.textSnippet = fi.absoluteFilePath();
            docEnt.locator.filePath = fi.absoluteFilePath();
            ctx.addEntity(docEnt, false);
        }

        bool parsedOk = false;
        QString parseErr;
        if (fmt == QLatin1String("dwg") || fmt == QLatin1String("dxf")) {
            parsedOk = indexDwgOrDxfFile(fi.absoluteFilePath(), ctx, 0, &parseErr);
        } else if (fmt == QLatin1String("xlsx")) {
            parsedOk = indexXlsxFile(fi.absoluteFilePath(), ctx, 0, &parseErr);
        } else if (fmt == QLatin1String("docx")) {
            parsedOk = indexDocxFile(fi.absoluteFilePath(), ctx, 0, &parseErr);
        } else if (fmt == QLatin1String("pdf")) {
            parsedOk = indexPdfFile(fi.absoluteFilePath(), ctx, 0, opts.enablePdfOcr, &parseErr);
        } else if (fmt == QLatin1String("ifc")) {
            parsedOk = indexIfcFile(fi.absoluteFilePath(), ctx, 0, &parseErr);
        } else if (fmt == QLatin1String("step")) {
            parsedOk = indexStepFile(fi.absoluteFilePath(), ctx, 0, &parseErr);
        } else if (fmt == QLatin1String("json")) {
            parsedOk = indexTwinJsonFile(fi.absoluteFilePath(), ctx, 0, &parseErr);
        }

        ctx.doc.parseMs = parseTimer.elapsed();
        if (parsedOk) {
            ctx.doc.status = QStringLiteral("ok");
            stats.parsedDocuments++;
        } else {
            ctx.doc.status = QStringLiteral("error");
            ctx.doc.errorText = parseErr;
            stats.failedDocuments++;
            stats.warnings.append(QStringLiteral("Failed to index %1: %2").arg(fi.fileName(), parseErr));
        }

        saveDocumentAndEntities(conn.db(), ctx.doc, ctx.entities, hasFts5);
        stats.updatedDocKeys.append(docKey);
        anyGraphMutated = true;
    }

    // Prune deleted local files
    if (pruneMissing && !stats.cancelled && !stats.limitHit) {
        for (auto it = existingDocs.constBegin(); it != existingDocs.constEnd(); ++it) {
            if (it.value().sourceKind != QLatin1String("local_file")) continue;
            if (!seenDocKeys.contains(it.key())) {
                deleteDocumentData(conn.db(), it.key(), hasFts5);
                stats.removedDocuments++;
                stats.removedDocKeys.append(it.key());
                anyGraphMutated = true;
            }
        }
    }

    if (!stats.cancelled && anyGraphMutated) {
        stats.totalEdges = rebuildAllEdges(conn.db());
    } else {
        stats.totalEdges = countTableRows(conn.db(), QStringLiteral("graph_edges"));
    }

    conn.db().commit();

    stats.totalDocuments = countTableRows(conn.db(), QStringLiteral("graph_documents"));
    stats.totalEntities = countTableRows(conn.db(), QStringLiteral("graph_entities"));
    stats.elapsedMs = totalTimer.elapsed();
    stats.ok = !stats.cancelled;
    return stats;
}

AiProjectGraphIndexStats AiProjectSemanticGraph::indexHostProject(IAiHostBridge *host,
                                                                  int projectId,
                                                                  const QString &sectionFilter,
                                                                  const AiProjectGraphIndexOptions &opts)
{
    QElapsedTimer totalTimer;
    totalTimer.start();

    AiProjectGraphIndexStats stats;
    if (!host) {
        stats.error = QStringLiteral("Host bridge is null.");
        return stats;
    }
    if (AiToolCancellation::isCancelled()) {
        stats.cancelled = true;
        stats.error = QStringLiteral("Indexing cancelled.");
        return stats;
    }

    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) {
        stats.error = conn.lastError();
        return stats;
    }
    QString schemaErr;
    bool hasFts5 = false;
    if (!ensureGraphSchema(conn.db(), opts.forceDisableFts5, &hasFts5, &schemaErr)) {
        stats.error = schemaErr;
        return stats;
    }
    stats.usedFts5 = hasFts5;

    QHash<QString, AiGraphDocumentRecord> existingDocs;
    {
        QSqlQuery q(conn.db());
        if (q.exec(QStringLiteral(
                "SELECT doc_key, source_kind, file_path, host_doc_id, project_id, doc_format,"
                " file_size, mtime_ms, file_version_max, sha256,"
                " doc_code, doc_title, doc_stage, doc_sheet, doc_revision,"
                " status, error_text, indexed_at_ms, parse_ms FROM graph_documents;"))) {
            while (q.next()) {
                const auto d = readDocRow(q);
                existingDocs.insert(d.docKey, d);
            }
        }
    }

    const QList<AiHostDocumentInfo> hostDocs = host->listProjectDrawings(projectId, sectionFilter, opts.maxFiles);
    QTemporaryDir dlDir;
    QSet<QString> seenDocKeys;
    bool anyMutated = false;

    conn.db().transaction();

    for (const auto &hd : hostDocs) {
        if (AiToolCancellation::isCancelled()) {
            stats.cancelled = true;
            stats.error = QStringLiteral("Indexing cancelled.");
            break;
        }
        if (opts.maxElapsedMs > 0 && totalTimer.elapsed() > opts.maxElapsedMs) {
            stats.limitHit = true;
            stats.warnings.append(QStringLiteral("Reached maxElapsedMs limit (%1 ms)").arg(opts.maxElapsedMs));
            break;
        }

        const QString extLower = hd.extension.trimmed().toLower().remove(QLatin1Char('.'));
        const QString fmt = (extLower == QLatin1String("stp")) ? QStringLiteral("step") : extLower;
        if (fmt != QLatin1String("dwg") && fmt != QLatin1String("dxf") &&
            fmt != QLatin1String("xlsx") && fmt != QLatin1String("docx") &&
            fmt != QLatin1String("pdf") && fmt != QLatin1String("ifc") &&
            fmt != QLatin1String("step")) {
            continue;
        }

        const QString docKey = canonicalDocKeyForHostDoc(hd.id);
        seenDocKeys.insert(docKey);

        if (existingDocs.contains(docKey)) {
            const auto &prev = existingDocs[docKey];
            if (prev.status == QLatin1String("ok") &&
                prev.fileVersionMax == hd.fileVersionMax &&
                hd.fileVersionMax > 0) {
                stats.skippedUnchangedDocuments++;
                continue;
            }
        }

        QElapsedTimer parseTimer;
        parseTimer.start();

        const QString tempFile = dlDir.filePath(QStringLiteral("doc_%1.%2").arg(hd.id).arg(fmt));
        QString dlErr;
        if (!host->downloadDocumentFile(hd.id, tempFile, &dlErr)) {
            stats.failedDocuments++;
            stats.warnings.append(QStringLiteral("DMS download failed for doc %1: %2").arg(hd.id).arg(dlErr));
            continue;
        }

        const QFileInfo fi(tempFile);
        ExtractionContext ctx;
        ctx.docKey = docKey;
        ctx.maxEntities = opts.maxEntitiesPerFile;
        ctx.doc.docKey = docKey;
        ctx.doc.sourceKind = QStringLiteral("host_dms");
        ctx.doc.filePath = !hd.treePath.isEmpty() ? hd.treePath
                                                  : (!hd.displayTitle.isEmpty() ? hd.displayTitle
                                                                                : QStringLiteral("%1.%2").arg(hd.code.isEmpty() ? QString::number(hd.id) : hd.code, fmt));
        ctx.doc.hostDocId = hd.id;
        ctx.doc.projectId = hd.projectId > 0 ? hd.projectId : projectId;
        ctx.doc.format = fmt;
        ctx.doc.fileSize = fi.size();
        ctx.doc.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
        ctx.doc.fileVersionMax = hd.fileVersionMax;
        ctx.doc.sha256 = computeFileSha256Hex(tempFile);
        ctx.doc.docCode = hd.code;
        ctx.doc.docTitle = hd.name.isEmpty() ? hd.displayTitle : hd.name;
        ctx.doc.docStage = hd.stage;
        ctx.doc.docSheet = hd.sheet;
        ctx.doc.docRevision = !hd.versionExt.isEmpty() ? hd.versionExt : hd.versionInt;
        ctx.doc.indexedAtMs = QDateTime::currentMSecsSinceEpoch();

        {
            AiGraphEntity docEnt;
            docEnt.entityKind = QStringLiteral("document");
            docEnt.rawKey = ctx.doc.docCode.isEmpty() ? ctx.doc.filePath : ctx.doc.docCode;
            docEnt.normalizedKey = normalizeEngineeringKey(docEnt.rawKey);
            docEnt.displayName = ctx.doc.docTitle.isEmpty() ? docEnt.rawKey : ctx.doc.docTitle;
            docEnt.textSnippet = ctx.doc.filePath;
            docEnt.revisionTag = ctx.doc.docRevision;
            docEnt.locator.filePath = ctx.doc.filePath;
            docEnt.locator.hostDocId = hd.id;
            ctx.addEntity(docEnt, false);
        }

        bool parsedOk = false;
        QString parseErr;
        if (fmt == QLatin1String("dwg") || fmt == QLatin1String("dxf")) {
            parsedOk = indexDwgOrDxfFile(tempFile, ctx, hd.id, &parseErr);
        } else if (fmt == QLatin1String("xlsx")) {
            parsedOk = indexXlsxFile(tempFile, ctx, hd.id, &parseErr);
        } else if (fmt == QLatin1String("docx")) {
            parsedOk = indexDocxFile(tempFile, ctx, hd.id, &parseErr);
        } else if (fmt == QLatin1String("pdf")) {
            parsedOk = indexPdfFile(tempFile, ctx, hd.id, opts.enablePdfOcr, &parseErr);
        } else if (fmt == QLatin1String("ifc")) {
            parsedOk = indexIfcFile(tempFile, ctx, hd.id, &parseErr);
        } else if (fmt == QLatin1String("step")) {
            parsedOk = indexStepFile(tempFile, ctx, hd.id, &parseErr);
        }

        // Replace temporary path with logical DMS path on extracted locators
        for (auto &e : ctx.entities) {
            e.locator.filePath = ctx.doc.filePath;
            e.locator.hostDocId = hd.id;
        }
        QFile::remove(tempFile);

        ctx.doc.parseMs = parseTimer.elapsed();
        if (parsedOk) {
            ctx.doc.status = QStringLiteral("ok");
            stats.parsedDocuments++;
        } else {
            ctx.doc.status = QStringLiteral("error");
            ctx.doc.errorText = parseErr;
            stats.failedDocuments++;
            stats.warnings.append(QStringLiteral("Failed to index DMS doc %1: %2").arg(hd.id).arg(parseErr));
        }
        saveDocumentAndEntities(conn.db(), ctx.doc, ctx.entities, hasFts5);
        stats.updatedDocKeys.append(docKey);
        anyMutated = true;
    }

    // Prune deleted DMS documents for this project
    if (!stats.cancelled && !stats.limitHit && sectionFilter.isEmpty()) {
        for (auto it = existingDocs.constBegin(); it != existingDocs.constEnd(); ++it) {
            if (it.value().sourceKind != QLatin1String("host_dms")) continue;
            if (projectId > 0 && it.value().projectId != projectId) continue;
            if (!seenDocKeys.contains(it.key())) {
                deleteDocumentData(conn.db(), it.key(), hasFts5);
                stats.removedDocuments++;
                stats.removedDocKeys.append(it.key());
                anyMutated = true;
            }
        }
    }

    if (!stats.cancelled && anyMutated) {
        stats.totalEdges = rebuildAllEdges(conn.db());
    } else {
        stats.totalEdges = countTableRows(conn.db(), QStringLiteral("graph_edges"));
    }

    conn.db().commit();

    stats.totalDocuments = countTableRows(conn.db(), QStringLiteral("graph_documents"));
    stats.totalEntities = countTableRows(conn.db(), QStringLiteral("graph_entities"));
    stats.elapsedMs = totalTimer.elapsed();
    stats.ok = !stats.cancelled;
    return stats;
}

QList<AiGraphDocumentRecord> AiProjectSemanticGraph::listDocuments() const
{
    QList<AiGraphDocumentRecord> out;
    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) return out;
    QSqlQuery q(conn.db());
    if (q.exec(QStringLiteral(
            "SELECT doc_key, source_kind, file_path, host_doc_id, project_id, doc_format,"
            " file_size, mtime_ms, file_version_max, sha256,"
            " doc_code, doc_title, doc_stage, doc_sheet, doc_revision,"
            " status, error_text, indexed_at_ms, parse_ms"
            " FROM graph_documents ORDER BY file_path ASC;"))) {
        while (q.next()) out.append(readDocRow(q));
    }
    return out;
}

QList<AiGraphEntity> AiProjectSemanticGraph::entitiesForDocument(const QString &docKey) const
{
    QList<AiGraphEntity> out;
    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) return out;
    QSqlQuery q(conn.db());
    q.prepare(QStringLiteral(
        "SELECT entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet,"
        " has_quantity, quantity, unit, revision_tag, extra_json,"
        " file_path, host_doc_id, sheet_or_layout, page_number, dwg_handle, cell_ref,"
        " paragraph_id, ifc_global_id, layer_name, bbox_json"
        " FROM graph_entities WHERE doc_key = ?;"));
    q.addBindValue(docKey);
    if (q.exec()) {
        while (q.next()) out.append(readEntityRow(q));
    }
    return out;
}

QList<AiGraphEdge> AiProjectSemanticGraph::edgesForDocument(const QString &docKey) const
{
    QList<AiGraphEdge> out;
    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) return out;
    QSqlQuery q(conn.db());
    q.prepare(QStringLiteral(
        "SELECT from_entity_id, to_entity_id, from_doc_key, to_doc_key,"
        " edge_kind, link_key, confidence, evidence, is_resolved"
        " FROM graph_edges WHERE from_doc_key = ? OR to_doc_key = ?;"));
    q.addBindValue(docKey);
    q.addBindValue(docKey);
    if (q.exec()) {
        while (q.next()) out.append(readEdgeRow(q));
    }
    return out;
}

QList<AiGraphEdge> AiProjectSemanticGraph::allEdges() const
{
    QList<AiGraphEdge> out;
    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) return out;
    QSqlQuery q(conn.db());
    if (q.exec(QStringLiteral(
            "SELECT from_entity_id, to_entity_id, from_doc_key, to_doc_key,"
            " edge_kind, link_key, confidence, evidence, is_resolved FROM graph_edges;"))) {
        while (q.next()) out.append(readEdgeRow(q));
    }
    return out;
}

QList<AiGraphEntity> AiProjectSemanticGraph::findEntitiesByNormalizedKey(const QString &key) const
{
    QList<AiGraphEntity> out;
    const QString norm = normalizeEngineeringKey(key);
    if (norm.isEmpty()) return out;
    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) return out;
    QSqlQuery q(conn.db());
    q.prepare(QStringLiteral(
        "SELECT entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet,"
        " has_quantity, quantity, unit, revision_tag, extra_json,"
        " file_path, host_doc_id, sheet_or_layout, page_number, dwg_handle, cell_ref,"
        " paragraph_id, ifc_global_id, layer_name, bbox_json"
        " FROM graph_entities WHERE normalized_key = ? OR normalized_key = ? OR normalized_key = ?;"));
    q.addBindValue(norm);
    q.addBindValue(QStringLiteral("AXIS:%1").arg(norm));
    q.addBindValue(QStringLiteral("ROOM:%1").arg(norm));
    if (q.exec()) {
        while (q.next()) out.append(readEntityRow(q));
    }
    return out;
}

QList<AiGraphEntity> AiProjectSemanticGraph::fullTextSearch(const QString &queryText,
                                                            int limit,
                                                            bool *usedFts5Out,
                                                            bool forceLikeFallback) const
{
    QList<AiGraphEntity> out;
    if (usedFts5Out) *usedFts5Out = false;
    const QString trimmed = queryText.trimmed();
    if (trimmed.isEmpty()) return out;
    const int cappedLimit = std::clamp(limit, 1, 500);

    ScopedGraphDb conn(mDbPath);
    if (!conn.isOpen()) return out;

    const QString normQuery = normalizeEngineeringKey(trimmed);
    const QStringList rawTokens = extractSearchTokens(normQuery);
    const bool tryFts5 = !forceLikeFallback && fts5TableExists(conn.db()) && !rawTokens.isEmpty();

    QSet<QString> seenIds;
    if (tryFts5) {
        QStringList matchParts;
        for (const QString &t : rawTokens) {
            QString esc = t;
            esc.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            matchParts << QStringLiteral("\"%1\"*").arg(esc);
        }
        const QString ftsExpr = matchParts.join(QStringLiteral(" AND "));
        QSqlQuery q(conn.db());
        q.prepare(QStringLiteral(
            "SELECT e.entity_id, e.doc_key, e.entity_kind, e.raw_key, e.normalized_key, e.display_name, e.text_snippet,"
            " e.has_quantity, e.quantity, e.unit, e.revision_tag, e.extra_json,"
            " e.file_path, e.host_doc_id, e.sheet_or_layout, e.page_number, e.dwg_handle, e.cell_ref,"
            " e.paragraph_id, e.ifc_global_id, e.layer_name, e.bbox_json"
            " FROM graph_entities_fts f"
            " JOIN graph_entities e ON e.entity_id = f.entity_id"
            " WHERE graph_entities_fts MATCH ?"
            " ORDER BY bm25(graph_entities_fts) ASC LIMIT ?;"));
        q.addBindValue(ftsExpr);
        q.addBindValue(cappedLimit);
        if (q.exec()) {
            if (usedFts5Out) *usedFts5Out = true;
            while (q.next()) {
                AiGraphEntity e = readEntityRow(q);
                if (!seenIds.contains(e.entityId)) {
                    seenIds.insert(e.entityId);
                    out.append(std::move(e));
                }
            }
        }
    }

    if (out.isEmpty()) {
        if (usedFts5Out) *usedFts5Out = false;
        const QString likeNorm = QStringLiteral("%%1%").arg(normQuery);
        const QString likeRaw = QStringLiteral("%%1%").arg(trimmed);
        QSqlQuery q(conn.db());
        q.prepare(QStringLiteral(
            "SELECT entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet,"
            " has_quantity, quantity, unit, revision_tag, extra_json,"
            " file_path, host_doc_id, sheet_or_layout, page_number, dwg_handle, cell_ref,"
            " paragraph_id, ifc_global_id, layer_name, bbox_json"
            " FROM graph_entities"
            " WHERE normalized_key LIKE ? OR raw_key LIKE ? OR display_name LIKE ? OR text_snippet LIKE ?"
            " LIMIT ?;"));
        q.addBindValue(likeNorm);
        q.addBindValue(likeRaw);
        q.addBindValue(likeRaw);
        q.addBindValue(likeRaw);
        q.addBindValue(cappedLimit);
        if (q.exec()) {
            while (q.next()) {
                AiGraphEntity e = readEntityRow(q);
                if (!seenIds.contains(e.entityId)) {
                    seenIds.insert(e.entityId);
                    out.append(std::move(e));
                }
            }
        }
    }
    return out;
}

QJsonObject AiGraphSearchHit::toJson() const
{
    return QJsonObject{
        {QStringLiteral("entity"), entity.toJson()},
        {QStringLiteral("score"), score},
        {QStringLiteral("match_reason"), matchReason}
    };
}

QJsonObject AiGraphSearchResult::toJson() const
{
    QJsonArray arr;
    for (const auto &h : hits) arr.append(h.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("used_fts5"), usedFts5},
        {QStringLiteral("query"), query},
        {QStringLiteral("normalized_query"), normalizedQuery},
        {QStringLiteral("total_documents_indexed"), totalDocumentsIndexed},
        {QStringLiteral("matched_documents_count"), matchedDocumentsCount},
        {QStringLiteral("hits_count"), hits.size()},
        {QStringLiteral("hits"), arr},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("error"), error}
    };
}

QJsonObject AiGraphAffectedDocument::toJson() const
{
    QJsonArray reasonsArr, entsArr;
    for (const QString &r : reasons) reasonsArr.append(r);
    for (const auto &e : matchedEntities) entsArr.append(e.toJson());
    return QJsonObject{
        {QStringLiteral("doc_key"), docKey},
        {QStringLiteral("file_path"), filePath},
        {QStringLiteral("host_doc_id"), hostDocId},
        {QStringLiteral("format"), format},
        {QStringLiteral("code"), docCode},
        {QStringLiteral("revision"), docRevision},
        {QStringLiteral("hop_distance"), hopDistance},
        {QStringLiteral("reasons"), reasonsArr},
        {QStringLiteral("matched_entities"), entsArr}
    };
}

QJsonObject AiGraphImpactResult::toJson() const
{
    QJsonArray seedsArr, docsArr, edgesArr, checksArr;
    for (const auto &s : seedEntities) seedsArr.append(s.toJson());
    for (const auto &d : affectedDocuments) docsArr.append(d.toJson());
    for (const auto &e : traversedEdges) edgesArr.append(e.toJson());
    for (const QString &c : recommendedChecks) checksArr.append(c);
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("target"), target},
        {QStringLiteral("normalized_target"), normalizedTarget},
        {QStringLiteral("max_hops"), maxHops},
        {QStringLiteral("seed_entities_count"), seedEntities.size()},
        {QStringLiteral("seed_entities"), seedsArr},
        {QStringLiteral("affected_documents_count"), affectedDocuments.size()},
        {QStringLiteral("affected_documents"), docsArr},
        {QStringLiteral("traversed_edges_count"), traversedEdges.size()},
        {QStringLiteral("traversed_edges"), edgesArr},
        {QStringLiteral("recommended_checks"), checksArr},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("error"), error}
    };
}

QJsonObject AiGraphHealthIssue::toJson() const
{
    QJsonObject o{
        {QStringLiteral("code"), code},
        {QStringLiteral("severity"), severity},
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

QJsonObject AiGraphHealthReport::toJson() const
{
    QJsonArray arr;
    for (const auto &i : issues) arr.append(i.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("total_documents"), totalDocuments},
        {QStringLiteral("total_entities"), totalEntities},
        {QStringLiteral("total_edges"), totalEdges},
        {QStringLiteral("broken_references_count"), brokenReferencesCount},
        {QStringLiteral("unresolved_xrefs_count"), unresolvedXrefsCount},
        {QStringLiteral("quantity_conflicts_count"), quantityConflictsCount},
        {QStringLiteral("power_conflicts_count"), powerConflictsCount},
        {QStringLiteral("revision_mismatches_count"), revisionMismatchesCount},
        {QStringLiteral("issues_count"), issues.size()},
        {QStringLiteral("issues"), arr},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("error"), error}
    };
}

AiGraphSearchResult AiProjectSemanticGraph::search(const AiGraphSearchRequest &req) const
{
    QElapsedTimer timer;
    timer.start();

    AiGraphSearchResult res;
    res.query = req.query.trimmed();
    res.normalizedQuery = normalizeEngineeringKey(res.query);
    if (res.query.isEmpty()) {
        res.error = QStringLiteral("Empty search query.");
        res.elapsedMs = timer.elapsed();
        return res;
    }

    const int cappedLimit = std::clamp(req.limit, 1, 500);
    const QList<AiGraphDocumentRecord> docs = listDocuments();
    res.totalDocumentsIndexed = docs.size();
    QHash<QString, QString> fmtByDoc;
    for (const auto &d : docs) fmtByDoc.insert(d.docKey, d.format);

    auto passesFilters = [&](const AiGraphEntity &e) -> bool {
        if (!req.entityKinds.isEmpty() && !req.entityKinds.contains(e.entityKind, Qt::CaseInsensitive)) {
            return false;
        }
        if (!req.formats.isEmpty()) {
            const QString fmt = fmtByDoc.value(e.docKey);
            if (!req.formats.contains(fmt, Qt::CaseInsensitive)) return false;
        }
        return true;
    };

    QHash<QString, AiGraphSearchHit> hitById;

    // 1. Exact normalized-key matches (highest rank = 1.0)
    const QList<AiGraphEntity> exactEnts = findEntitiesByNormalizedKey(res.query);
    for (const auto &e : exactEnts) {
        if (!passesFilters(e)) continue;
        AiGraphSearchHit h;
        h.entity = e;
        h.score = 1.0;
        if (e.entityKind == QLatin1String("spec_item") || e.entityKind == QLatin1String("title_block")) {
            h.score = 1.05;
        }
        h.matchReason = QStringLiteral("exact_normalized_key");
        hitById.insert(e.entityId, std::move(h));
    }

    // 2. Full-text search (FTS5 or LIKE fallback)
    bool usedFts = false;
    const QList<AiGraphEntity> ftsEnts = fullTextSearch(res.query, cappedLimit * 2, &usedFts, req.forceLikeFallback);
    res.usedFts5 = usedFts;
    int rankIdx = 0;
    for (const auto &e : ftsEnts) {
        ++rankIdx;
        if (!passesFilters(e)) continue;
        if (hitById.contains(e.entityId)) continue;
        AiGraphSearchHit h;
        h.entity = e;
        if (!res.normalizedQuery.isEmpty() && e.normalizedKey.contains(res.normalizedQuery)) {
            h.score = 0.88 - std::min(0.15, rankIdx * 0.005);
            h.matchReason = QStringLiteral("normalized_substring");
        } else {
            h.score = (usedFts ? 0.72 : 0.58) - std::min(0.2, rankIdx * 0.005);
            h.matchReason = usedFts ? QStringLiteral("fts5_bm25") : QStringLiteral("like_fallback");
        }
        hitById.insert(e.entityId, std::move(h));
    }

    QList<AiGraphSearchHit> sorted = hitById.values();
    std::sort(sorted.begin(), sorted.end(), [](const AiGraphSearchHit &a, const AiGraphSearchHit &b) {
        if (std::abs(a.score - b.score) > 1e-6) return a.score > b.score;
        if (a.entity.locator.filePath != b.entity.locator.filePath) {
            return a.entity.locator.filePath < b.entity.locator.filePath;
        }
        return a.entity.entityId < b.entity.entityId;
    });
    if (sorted.size() > cappedLimit) sorted.resize(cappedLimit);

    QSet<QString> matchedDocs;
    for (const auto &h : sorted) matchedDocs.insert(h.entity.docKey);

    res.hits = std::move(sorted);
    res.matchedDocumentsCount = matchedDocs.size();
    res.ok = true;
    res.elapsedMs = timer.elapsed();
    return res;
}

AiGraphImpactResult AiProjectSemanticGraph::analyzeImpact(const AiGraphImpactRequest &req) const
{
    QElapsedTimer timer;
    timer.start();

    AiGraphImpactResult res;
    res.target = req.target.trimmed();
    res.normalizedTarget = normalizeEngineeringKey(res.target);
    res.maxHops = std::clamp(req.maxHops, 1, 4);
    if (res.target.isEmpty()) {
        res.error = QStringLiteral("Empty impact target.");
        res.elapsedMs = timer.elapsed();
        return res;
    }

    const QList<AiGraphDocumentRecord> docs = listDocuments();
    QHash<QString, AiGraphDocumentRecord> docByKey;
    for (const auto &d : docs) docByKey.insert(d.docKey, d);

    // Load all entities and edges once for fast in-memory BFS
    QHash<QString, AiGraphEntity> entById;
    QHash<QString, QList<QString>> entIdsByDoc;
    QHash<QString, QList<QString>> entIdsByNorm;
    {
        ScopedGraphDb conn(mDbPath);
        if (!conn.isOpen()) {
            res.error = conn.lastError();
            res.elapsedMs = timer.elapsed();
            return res;
        }
        QSqlQuery q(conn.db());
        if (q.exec(QStringLiteral(
                "SELECT entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet,"
                " has_quantity, quantity, unit, revision_tag, extra_json,"
                " file_path, host_doc_id, sheet_or_layout, page_number, dwg_handle, cell_ref,"
                " paragraph_id, ifc_global_id, layer_name, bbox_json FROM graph_entities;"))) {
            while (q.next()) {
                AiGraphEntity e = readEntityRow(q);
                entIdsByDoc[e.docKey].append(e.entityId);
                if (!e.normalizedKey.isEmpty()) entIdsByNorm[e.normalizedKey].append(e.entityId);
                entById.insert(e.entityId, std::move(e));
            }
        }
    }

    const QList<AiGraphEdge> edges = allEdges();
    QHash<QString, QList<int>> edgesByFromEnt;
    QHash<QString, QList<int>> edgesByToEnt;
    QHash<QString, QList<int>> edgesByDoc;
    for (int i = 0; i < edges.size(); ++i) {
        const auto &ed = edges[i];
        if (!ed.fromEntityId.isEmpty()) edgesByFromEnt[ed.fromEntityId].append(i);
        if (!ed.toEntityId.isEmpty()) edgesByToEnt[ed.toEntityId].append(i);
        if (!ed.fromDocKey.isEmpty()) edgesByDoc[ed.fromDocKey].append(i);
        if (!ed.toDocKey.isEmpty() && ed.toDocKey != ed.fromDocKey) edgesByDoc[ed.toDocKey].append(i);
    }

    // Determine seed entities & seed documents
    QSet<QString> seedEntityIds;
    QSet<QString> seedDocKeys;

    // Case A: target matches a file path, filename, or docKey
    const QString targetCanon = canonicalDocKeyForFile(res.target);
    const QString targetBase = QFileInfo(res.target).fileName();
    for (const auto &d : docs) {
        if (d.docKey == res.target || d.docKey == targetCanon ||
            (!targetBase.isEmpty() && QFileInfo(d.filePath).fileName().compare(targetBase, Qt::CaseInsensitive) == 0) ||
            (!d.docCode.isEmpty() && normalizeEngineeringKey(d.docCode) == res.normalizedTarget)) {
            seedDocKeys.insert(d.docKey);
            for (const QString &eid : entIdsByDoc.value(d.docKey)) {
                const auto &e = entById[eid];
                if (e.entityKind == QLatin1String("document") ||
                    e.entityKind == QLatin1String("equipment_mark") ||
                    e.entityKind == QLatin1String("spec_item") ||
                    e.entityKind == QLatin1String("eskd_code") ||
                    e.entityKind == QLatin1String("doc_code") ||
                    e.entityKind == QLatin1String("title_block") ||
                    e.entityKind == QLatin1String("xref") ||
                    e.entityKind == QLatin1String("axis")) {
                    seedEntityIds.insert(eid);
                }
            }
        }
    }

    // Case B: target matches normalized entity key (including AXIS:/ROOM: prefix)
    if (seedEntityIds.isEmpty()) {
        for (const QString &candKey : {res.normalizedTarget,
                                       QStringLiteral("AXIS:%1").arg(res.normalizedTarget),
                                       QStringLiteral("ROOM:%1").arg(res.normalizedTarget)}) {
            for (const QString &eid : entIdsByNorm.value(candKey)) {
                seedEntityIds.insert(eid);
                seedDocKeys.insert(entById[eid].docKey);
            }
        }
    }

    // Case C: fallback to full-text search
    if (seedEntityIds.isEmpty()) {
        const auto ftsHits = fullTextSearch(res.target, 15);
        for (const auto &e : ftsHits) {
            seedEntityIds.insert(e.entityId);
            seedDocKeys.insert(e.docKey);
        }
    }

    // BFS over entities + cross-doc edges
    QHash<QString, int> visitedEntDist;
    QHash<QString, int> docHopDist;
    QHash<QString, QSet<QString>> docReasons;
    QHash<QString, QSet<QString>> docMatchedEnts;
    QSet<int> traversedEdgeIdxs;
    QList<QPair<QString, int>> queue;

    for (const QString &eid : seedEntityIds) {
        visitedEntDist.insert(eid, 0);
        queue.append({eid, 0});
        const auto &e = entById[eid];
        res.seedEntities.append(e);
        if (!docHopDist.contains(e.docKey) || docHopDist[e.docKey] > 0) docHopDist[e.docKey] = 0;
        docMatchedEnts[e.docKey].insert(eid);
        docReasons[e.docKey].insert(QStringLiteral("Direct match: %1 (%2)").arg(e.rawKey, e.entityKind));
    }

    int head = 0;
    while (head < queue.size() && visitedEntDist.size() < req.maxNodes) {
        const auto [curEid, dist] = queue[head++];
        if (dist >= res.maxHops) continue;

        auto enqueueEnt = [&](const QString &nextEid, int nextDist, const QString &reason) {
            if (!entById.contains(nextEid)) return;
            const auto &ne = entById[nextEid];
            if (!docHopDist.contains(ne.docKey) || nextDist < docHopDist[ne.docKey]) {
                docHopDist[ne.docKey] = nextDist;
            }
            docMatchedEnts[ne.docKey].insert(nextEid);
            if (!reason.isEmpty()) docReasons[ne.docKey].insert(reason);
            if (!visitedEntDist.contains(nextEid)) {
                visitedEntDist.insert(nextEid, nextDist);
                queue.append({nextEid, nextDist});
            }
        };

        // Outgoing & incoming edges for curEid
        const QList<int> incident = edgesByFromEnt.value(curEid) + edgesByToEnt.value(curEid);
        for (int ei : incident) {
            const auto &ed = edges[ei];
            traversedEdgeIdxs.insert(ei);
            const QString otherEid = (ed.fromEntityId == curEid) ? ed.toEntityId : ed.fromEntityId;
            if (!otherEid.isEmpty() && entById.contains(otherEid)) {
                enqueueEnt(otherEid, dist + 1,
                           QStringLiteral("%1 (%2)").arg(ed.edgeKind, ed.linkKey));
            }
        }

        // Also hop across documents sharing the same normalized key
        const auto &curE = entById[curEid];
        if (!curE.normalizedKey.isEmpty() && curE.entityKind != QLatin1String("layer") &&
            curE.entityKind != QLatin1String("sheet")) {
            for (const QString &sibId : entIdsByNorm.value(curE.normalizedKey)) {
                if (sibId == curEid) continue;
                const auto &se = entById[sibId];
                if (se.docKey == curE.docKey) continue;
                enqueueEnt(sibId, dist + 1,
                           QStringLiteral("Shared key %1 across documents").arg(curE.rawKey));
            }
        }
    }

    // Build affectedDocuments sorted by (hopDistance, filePath)
    QList<AiGraphAffectedDocument> affected;
    for (auto it = docHopDist.constBegin(); it != docHopDist.constEnd(); ++it) {
        const auto &d = docByKey.value(it.key());
        AiGraphAffectedDocument ad;
        ad.docKey = it.key();
        ad.filePath = d.filePath;
        ad.hostDocId = d.hostDocId;
        ad.format = d.format;
        ad.docCode = d.docCode;
        ad.docRevision = d.docRevision;
        ad.hopDistance = it.value();
        ad.reasons = docReasons.value(it.key()).values();
        ad.reasons.sort();
        for (const QString &eid : docMatchedEnts.value(it.key())) {
            if (entById.contains(eid)) ad.matchedEntities.append(entById[eid]);
        }
        affected.append(std::move(ad));
    }
    std::sort(affected.begin(), affected.end(), [](const AiGraphAffectedDocument &a, const AiGraphAffectedDocument &b) {
        if (a.hopDistance != b.hopDistance) return a.hopDistance < b.hopDistance;
        return a.filePath < b.filePath;
    });

    // Generate concrete actionable engineering checks
    QSet<QString> checkDedup;
    for (const auto &ad : affected) {
        const QString fname = QFileInfo(ad.filePath).fileName();
        QString firstLoc;
        if (!ad.matchedEntities.isEmpty()) {
            firstLoc = ad.matchedEntities.first().locator.humanLabel();
        }
        QString rec;
        if (ad.format == QLatin1String("xlsx")) {
            rec = QStringLiteral("Проверить/обновить спецификацию %1 (%2): количества, марки и формулы итогов.")
                      .arg(fname, firstLoc);
        } else if (ad.format == QLatin1String("dwg") || ad.format == QLatin1String("dxf")) {
            rec = QStringLiteral("Проверить чертёж %1 (%2): блоки, выноски, основную надпись и XRef-зависимости.")
                      .arg(fname, firstLoc);
        } else if (ad.format == QLatin1String("docx")) {
            rec = QStringLiteral("Проверить текстовую часть/ПЗ %1 (%2): упоминания марок, мощности и ссылки на листы.")
                      .arg(fname, firstLoc);
        } else if (ad.format == QLatin1String("pdf")) {
            rec = QStringLiteral("Перевыпустить/сверить PDF %1 (%2) и обновить штамп/Изм.")
                      .arg(fname, firstLoc);
        } else if (ad.format == QLatin1String("ifc") || ad.format == QLatin1String("step")) {
            rec = QStringLiteral("Синхронизировать 3D/BIM-модель %1 (%2) и перепроверить коллизии.")
                      .arg(fname, firstLoc);
        } else {
            rec = QStringLiteral("Проверить затронутый файл %1 (%2).").arg(fname, firstLoc);
        }
        if (!checkDedup.contains(rec)) {
            checkDedup.insert(rec);
            res.recommendedChecks.append(rec);
        }
    }

    for (int ei : traversedEdgeIdxs) {
        res.traversedEdges.append(edges[ei]);
    }
    res.affectedDocuments = std::move(affected);
    res.ok = true;
    res.elapsedMs = timer.elapsed();
    return res;
}

AiGraphHealthReport AiProjectSemanticGraph::checkHealthAndRevisions() const
{
    QElapsedTimer timer;
    timer.start();

    AiGraphHealthReport rep;
    const QList<AiGraphDocumentRecord> docs = listDocuments();
    QHash<QString, AiGraphDocumentRecord> docByKey;
    for (const auto &d : docs) docByKey.insert(d.docKey, d);
    rep.totalDocuments = docs.size();

    QList<AiGraphEntity> allEnts;
    QHash<QString, AiGraphEntity> entById;
    {
        ScopedGraphDb conn(mDbPath);
        if (!conn.isOpen()) {
            rep.error = conn.lastError();
            rep.elapsedMs = timer.elapsed();
            return rep;
        }
        QSqlQuery q(conn.db());
        if (q.exec(QStringLiteral(
                "SELECT entity_id, doc_key, entity_kind, raw_key, normalized_key, display_name, text_snippet,"
                " has_quantity, quantity, unit, revision_tag, extra_json,"
                " file_path, host_doc_id, sheet_or_layout, page_number, dwg_handle, cell_ref,"
                " paragraph_id, ifc_global_id, layer_name, bbox_json FROM graph_entities;"))) {
            while (q.next()) {
                AiGraphEntity e = readEntityRow(q);
                entById.insert(e.entityId, e);
                allEnts.append(std::move(e));
            }
        }
    }
    rep.totalEntities = allEnts.size();

    const QList<AiGraphEdge> edges = allEdges();
    rep.totalEdges = edges.size();

    // 1. Broken references & unresolved XRefs (edges with resolved == false)
    for (const auto &ed : edges) {
        if (ed.resolved) continue;
        AiGraphHealthIssue iss;
        if (ed.edgeKind == QLatin1String("xref_depends_on")) {
            iss.code = QStringLiteral("unresolved_xref");
            iss.severity = QStringLiteral("error");
            rep.unresolvedXrefsCount++;
        } else {
            iss.code = QStringLiteral("broken_reference");
            iss.severity = QStringLiteral("warning");
            rep.brokenReferencesCount++;
        }
        iss.linkKey = ed.linkKey;
        iss.summary = ed.evidence.isEmpty()
            ? QStringLiteral("Unresolved link %1").arg(ed.linkKey)
            : ed.evidence;
        if (entById.contains(ed.fromEntityId)) {
            iss.locatorA = entById[ed.fromEntityId].locator;
        } else {
            iss.locatorA.filePath = docByKey.value(ed.fromDocKey).filePath;
        }
        iss.details = QJsonObject{{QStringLiteral("edge_kind"), ed.edgeKind}};
        rep.issues.append(std::move(iss));
    }

    // 2. Quantity and Power conflicts for the same normalized mark across distinct documents
    struct MarkObs {
        QString docKey;
        AiGraphEntity entity;
        bool hasQty = false;
        double qty = 0.0;
        bool hasPower = false;
        double powerKw = 0.0;
    };
    QHash<QString, QList<MarkObs>> obsByNormKey;
    for (const auto &e : allEnts) {
        if (e.entityKind != QLatin1String("spec_item") &&
            e.entityKind != QLatin1String("equipment_mark") &&
            e.entityKind != QLatin1String("eskd_code")) {
            continue;
        }
        if (e.normalizedKey.isEmpty()) continue;
        const bool hasP = e.extra.contains(QStringLiteral("power_kw"));
        if (!e.hasQuantity && !hasP) continue;
        MarkObs mo;
        mo.docKey = e.docKey;
        mo.entity = e;
        mo.hasQty = e.hasQuantity;
        mo.qty = e.quantity;
        mo.hasPower = hasP;
        mo.powerKw = hasP ? e.extra.value(QStringLiteral("power_kw")).toDouble() : 0.0;
        obsByNormKey[e.normalizedKey].append(std::move(mo));
    }

    for (auto it = obsByNormKey.constBegin(); it != obsByNormKey.constEnd(); ++it) {
        const QString &normKey = it.key();
        const QList<MarkObs> &obs = it.value();

        // Pick one canonical observation per document for qty and for power
        QHash<QString, MarkObs> qtyByDoc;
        QHash<QString, MarkObs> powerByDoc;
        for (const auto &mo : obs) {
            if (mo.hasQty) {
                if (!qtyByDoc.contains(mo.docKey) || mo.entity.entityKind == QLatin1String("spec_item")) {
                    qtyByDoc.insert(mo.docKey, mo);
                }
            }
            if (mo.hasPower) {
                if (!powerByDoc.contains(mo.docKey) || mo.entity.entityKind == QLatin1String("spec_item")) {
                    powerByDoc.insert(mo.docKey, mo);
                }
            }
        }

        if (qtyByDoc.size() >= 2) {
            const QList<QString> dkeys = qtyByDoc.keys();
            const MarkObs &first = qtyByDoc[dkeys.first()];
            for (int i = 1; i < dkeys.size(); ++i) {
                const MarkObs &other = qtyByDoc[dkeys[i]];
                if (std::abs(first.qty - other.qty) > 1e-6) {
                    AiGraphHealthIssue iss;
                    iss.code = QStringLiteral("quantity_conflict");
                    iss.severity = QStringLiteral("error");
                    iss.linkKey = normKey;
                    iss.summary = QStringLiteral("Конфликт количества для %1: %2 (%3) vs %4 (%5)")
                                      .arg(first.entity.rawKey)
                                      .arg(first.qty)
                                      .arg(QFileInfo(first.entity.locator.filePath).fileName())
                                      .arg(other.qty)
                                      .arg(QFileInfo(other.entity.locator.filePath).fileName());
                    iss.locatorA = first.entity.locator;
                    iss.locatorB = other.entity.locator;
                    iss.details = QJsonObject{
                        {QStringLiteral("qty_a"), first.qty},
                        {QStringLiteral("qty_b"), other.qty},
                        {QStringLiteral("unit_a"), first.entity.unit},
                        {QStringLiteral("unit_b"), other.entity.unit}
                    };
                    rep.issues.append(std::move(iss));
                    rep.quantityConflictsCount++;
                    break;
                }
            }
        }

        if (powerByDoc.size() >= 2) {
            const QList<QString> dkeys = powerByDoc.keys();
            const MarkObs &first = powerByDoc[dkeys.first()];
            for (int i = 1; i < dkeys.size(); ++i) {
                const MarkObs &other = powerByDoc[dkeys[i]];
                if (std::abs(first.powerKw - other.powerKw) > 1e-6) {
                    AiGraphHealthIssue iss;
                    iss.code = QStringLiteral("power_conflict");
                    iss.severity = QStringLiteral("error");
                    iss.linkKey = normKey;
                    iss.summary = QStringLiteral("Конфликт мощности для %1: %2 кВт (%3) vs %4 кВт (%5)")
                                      .arg(first.entity.rawKey)
                                      .arg(first.powerKw)
                                      .arg(QFileInfo(first.entity.locator.filePath).fileName())
                                      .arg(other.powerKw)
                                      .arg(QFileInfo(other.entity.locator.filePath).fileName());
                    iss.locatorA = first.entity.locator;
                    iss.locatorB = other.entity.locator;
                    iss.details = QJsonObject{
                        {QStringLiteral("power_kw_a"), first.powerKw},
                        {QStringLiteral("power_kw_b"), other.powerKw}
                    };
                    rep.issues.append(std::move(iss));
                    rep.powerConflictsCount++;
                    break;
                }
            }
        }
    }

    // 3. Revision mismatches (different Изм. for the same normalized doc_code across documents)
    struct RevObs {
        QString docKey;
        QString rawCode;
        QString rev;
        AiGraphLocator loc;
    };
    QHash<QString, QHash<QString, RevObs>> revByCodeAndDoc;
    for (const auto &d : docs) {
        if (!d.docCode.trimmed().isEmpty() && !d.docRevision.trimmed().isEmpty()) {
            const QString normCode = normalizeEngineeringKey(d.docCode);
            RevObs ro;
            ro.docKey = d.docKey;
            ro.rawCode = d.docCode;
            ro.rev = d.docRevision.trimmed();
            ro.loc.filePath = d.filePath;
            ro.loc.hostDocId = d.hostDocId;
            revByCodeAndDoc[normCode].insert(d.docKey, ro);
        }
    }
    for (const auto &e : allEnts) {
        if ((e.entityKind == QLatin1String("doc_code") || e.entityKind == QLatin1String("title_block")) &&
            !e.normalizedKey.isEmpty() && !e.revisionTag.trimmed().isEmpty()) {
            if (!revByCodeAndDoc[e.normalizedKey].contains(e.docKey)) {
                RevObs ro;
                ro.docKey = e.docKey;
                ro.rawCode = e.rawKey;
                ro.rev = e.revisionTag.trimmed();
                ro.loc = e.locator;
                revByCodeAndDoc[e.normalizedKey].insert(e.docKey, ro);
            }
        }
    }

    for (auto it = revByCodeAndDoc.constBegin(); it != revByCodeAndDoc.constEnd(); ++it) {
        const auto &byDoc = it.value();
        if (byDoc.size() < 2) continue;
        const QList<QString> dkeys = byDoc.keys();
        const RevObs &first = byDoc[dkeys.first()];
        for (int i = 1; i < dkeys.size(); ++i) {
            const RevObs &other = byDoc[dkeys[i]];
            if (first.rev != other.rev) {
                AiGraphHealthIssue iss;
                iss.code = QStringLiteral("revision_mismatch");
                iss.severity = QStringLiteral("warning");
                iss.linkKey = it.key();
                iss.summary = QStringLiteral("Рассинхрон Изм. для %1: Изм. %2 (%3) vs Изм. %4 (%5)")
                                  .arg(first.rawCode, first.rev, QFileInfo(first.loc.filePath).fileName(),
                                       other.rev, QFileInfo(other.loc.filePath).fileName());
                iss.locatorA = first.loc;
                iss.locatorB = other.loc;
                iss.details = QJsonObject{
                    {QStringLiteral("revision_a"), first.rev},
                    {QStringLiteral("revision_b"), other.rev}
                };
                rep.issues.append(std::move(iss));
                rep.revisionMismatchesCount++;
                break;
            }
        }
    }

    rep.ok = true;
    rep.elapsedMs = timer.elapsed();
    return rep;
}
