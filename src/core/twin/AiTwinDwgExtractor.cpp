#include "AiTwinDwgExtractor.h"
#include "twin/AiProjectTwinSync.h"
#include "../AiFileBoundaryPolicy.h"
#include "../AiDwgEngine.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>

namespace {

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

QString sanitizeToken(QString s, const QString &fallback)
{
    s = s.trimmed();
    s.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_-]+")), QStringLiteral("_"));
    while (s.contains(QStringLiteral("__"))) {
        s.replace(QStringLiteral("__"), QStringLiteral("_"));
    }
    while (s.startsWith(QLatin1Char('_'))) s.remove(0, 1);
    while (s.endsWith(QLatin1Char('_'))) s.chop(1);
    if (s.size() > 48) s = s.left(48);
    return s.isEmpty() ? fallback : s;
}

QString inferLevelFromFilename(const QString &path, const QString &fallbackLevel)
{
    const QString base = QFileInfo(path).completeBaseName().toLower();
    static const QRegularExpression reFloor(QStringLiteral("(?:^|[^0-9])(l|f|fl|floor|et|эт|этаж|plan_?)([1-9])(?:$|[^0-9])|([1-9])(?:f|эт|этаж)(?:$|[^a-zа-я0-9])"));
    const QRegularExpressionMatch m = reFloor.match(base);
    if (m.hasMatch()) {
        QString num = m.captured(2);
        if (num.isEmpty()) num = m.captured(3);
        if (!num.isEmpty()) {
            return QStringLiteral("L%1").arg(num);
        }
    }
    if (base.contains(QLatin1String("_2f")) || base.contains(QLatin1String("l2")) ||
        base.contains(QLatin1String("plan_2")) || base.contains(QLatin1String("этаж_2"))) {
        return QStringLiteral("L2");
    }
    if (base.contains(QLatin1String("_3f")) || base.contains(QLatin1String("l3")) ||
        base.contains(QLatin1String("plan_3")) || base.contains(QLatin1String("этаж_3"))) {
        return QStringLiteral("L3");
    }
    return fallbackLevel.trimmed().isEmpty() ? QStringLiteral("L1") : fallbackLevel.trimmed();
}

int levelRankFromId(const QString &levelId)
{
    static const QRegularExpression re(QStringLiteral("(\\d+)"));
    const QRegularExpressionMatch m = re.match(levelId);
    if (m.hasMatch()) {
        bool ok = false;
        const int v = m.captured(1).toInt(&ok);
        if (ok) return v;
    }
    return 1;
}

QString inferArtifactKind(const QString &path, const QJsonObject &payload, const QString &discipline)
{
    const QString base = QFileInfo(path).completeBaseName().toLower();
    const QString disc = discipline.trimmed().toLower();
    if (base.contains(QLatin1String("razrez")) || base.contains(QLatin1String("section")) || base.contains(QLatin1String("разрез"))) {
        return QStringLiteral("dwg_section");
    }
    if (base.contains(QLatin1String("facade")) || base.contains(QLatin1String("fasad")) || base.contains(QLatin1String("фасад"))) {
        return QStringLiteral("dwg_elevation");
    }
    if (base.contains(QLatin1String("spec")) || base.contains(QLatin1String("boq")) || base.contains(QLatin1String("специф"))) {
        return QStringLiteral("dwg_spec");
    }
    if (base.contains(QLatin1String("eom")) || base.contains(QLatin1String("ov")) || base.contains(QLatin1String("vk")) ||
        disc == QLatin1String("eom") || disc == QLatin1String("mep")) {
        return QStringLiteral("dwg_plan");
    }
    const QJsonArray tables = payload.value(QStringLiteral("tables")).toArray();
    const QJsonArray rooms = payload.value(QStringLiteral("rooms")).toArray();
    const QJsonObject datums = payload.value(QStringLiteral("datums")).toObject();
    if (!tables.isEmpty() && rooms.isEmpty() &&
        datums.value(QStringLiteral("x")).toArray().isEmpty() &&
        datums.value(QStringLiteral("y")).toArray().isEmpty()) {
        return QStringLiteral("dwg_spec");
    }
    return QStringLiteral("dwg_plan");
}

QString computeFileSha256(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) return QString();
    return QString::fromLatin1(hash.result().toHex());
}

QString resolveRelativeProjectRoot(const AiTwinDwgExtractionOptions &opts)
{
    QString root = opts.projectRoot.trimmed();
    if (!root.isEmpty()) {
        return QFileInfo(root).absoluteFilePath();
    }
    const QString out = opts.outputPath.trimmed();
    if (!out.isEmpty()) {
        const QDir outDir = QFileInfo(out).absoluteDir();
        if (outDir.dirName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0) {
            return QFileInfo(outDir.absolutePath()).absolutePath();
        }
        return outDir.absolutePath();
    }
    return QString();
}

QString makeArtifactPath(const QString &sourcePath, const QString &baseRoot)
{
    const QString absSrc = QFileInfo(sourcePath).absoluteFilePath();
    if (!baseRoot.isEmpty()) {
        QString cleanRoot = QDir::cleanPath(baseRoot);
        if (!cleanRoot.endsWith(QLatin1Char('/'))) cleanRoot += QLatin1Char('/');
        const QString cleanSrc = QDir::cleanPath(absSrc);
#ifdef Q_OS_WIN
        const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
        const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
        if (cleanSrc.startsWith(cleanRoot, cs)) {
            return QDir(baseRoot).relativeFilePath(absSrc).replace(QLatin1Char('\\'), QLatin1Char('/'));
        }
    }
    return absSrc.trimmed().replace(QLatin1Char('\\'), QLatin1Char('/'));
}

struct DatumItem
{
    QString id;
    double coordMm = 0.0;
    QString sourceFile;
};

void enrichRoomsFromTables(const QJsonObject &payload, QJsonArray &roomsInOut)
{
    const QJsonArray tables = payload.value(QStringLiteral("tables")).toArray();
    if (tables.isEmpty()) return;

    struct ExplicationRow
    {
        QString number;
        QString name;
        double areaM2 = 0.0;
    };
    QList<ExplicationRow> exRows;
    for (const QJsonValue &tv : tables) {
        const QJsonObject tObj = tv.toObject();
        const QString title = tObj.value(QStringLiteral("title")).toString().toLower();
        const QJsonArray rows = tObj.value(QStringLiteral("rows")).toArray();
        if (rows.isEmpty()) continue;

        bool looksLikeExplication = title.contains(QLatin1String("экспликац")) || title.contains(QLatin1String("помещ"));
        int numCol = 0;
        int nameCol = 1;
        int areaCol = 2;
        int startRow = 0;

        for (int r = 0; r < std::min<int>(3, rows.size()); ++r) {
            const QJsonArray row = rows.at(r).toArray();
            for (int c = 0; c < row.size(); ++c) {
                const QString cell = row.at(c).toString().trimmed().toLower();
                if (cell.contains(QLatin1String("номер")) || cell == QLatin1String("№") || cell == QLatin1String("num")) {
                    numCol = c;
                    looksLikeExplication = true;
                    startRow = r + 1;
                } else if (cell.contains(QLatin1String("наимен")) || cell.contains(QLatin1String("name"))) {
                    nameCol = c;
                    looksLikeExplication = true;
                    startRow = r + 1;
                } else if (cell.contains(QLatin1String("площ")) || cell.contains(QLatin1String("area"))) {
                    areaCol = c;
                    looksLikeExplication = true;
                    startRow = r + 1;
                }
            }
        }
        if (!looksLikeExplication) continue;

        for (int r = startRow; r < rows.size(); ++r) {
            const QJsonArray row = rows.at(r).toArray();
            if (row.size() <= std::max({numCol, nameCol, areaCol})) continue;
            const QString num = row.at(numCol).toString().trimmed();
            const QString name = row.at(nameCol).toString().trimmed();
            if (num.isEmpty() && name.isEmpty()) continue;
            if (name.toLower().contains(QLatin1String("итого"))) continue;
            QString areaStr = row.at(areaCol).toString().trimmed().replace(QLatin1Char(','), QLatin1Char('.'));
            static const QRegularExpression numRe(QStringLiteral("\\d+(?:\\.\\d+)?"));
            const QRegularExpressionMatch am = numRe.match(areaStr);
            double area = am.hasMatch() ? am.captured(0).toDouble() : 0.0;
            if (!name.isEmpty()) {
                exRows.append(ExplicationRow{num, name, area});
            }
        }
    }

    if (exRows.isEmpty()) return;

    for (int i = 0; i < roomsInOut.size(); ++i) {
        QJsonObject rObj = roomsInOut.at(i).toObject();
        const QString rNum = rObj.value(QStringLiteral("number")).toString().trimmed();
        const QString rName = rObj.value(QStringLiteral("name")).toString().trimmed();
        double rArea = rObj.value(QStringLiteral("area_m2")).toDouble(0.0);
        for (const ExplicationRow &er : exRows) {
            const bool matchNum = (!rNum.isEmpty() && !er.number.isEmpty() && rNum.compare(er.number, Qt::CaseInsensitive) == 0);
            const bool matchName = (!rName.isEmpty() && !er.name.isEmpty() && rName.compare(er.name, Qt::CaseInsensitive) == 0);
            if (matchNum || matchName) {
                if (rName.isEmpty() && !er.name.isEmpty()) rObj.insert(QStringLiteral("name"), er.name);
                if (rNum.isEmpty() && !er.number.isEmpty()) rObj.insert(QStringLiteral("number"), er.number);
                if (rArea <= 0.0 && er.areaM2 > 0.0) rObj.insert(QStringLiteral("area_m2"), er.areaM2);
                roomsInOut[i] = rObj;
                break;
            }
        }
    }

    if (roomsInOut.isEmpty()) {
        for (const ExplicationRow &er : exRows) {
            roomsInOut.append(QJsonObject{
                {QStringLiteral("number"), er.number},
                {QStringLiteral("name"), er.name},
                {QStringLiteral("area_m2"), er.areaM2},
                {QStringLiteral("has_bounds_mm"), false},
                {QStringLiteral("source"), QStringLiteral("explication_table")}
            });
        }
    }
}

// ---------------------------------------------------------------------------
// S6-04: стены из двойных линий
// ---------------------------------------------------------------------------

constexpr double kWallGapMinMm = 80.0;
constexpr double kWallGapMaxMm = 650.0;
constexpr double kOpeningMinMm = 400.0;
constexpr double kOpeningMaxMm = 4000.0;       // без блока/дуги в разрыве
constexpr double kOpeningMaxMarkedMm = 8000.0; // ворота и витражи с блоком
constexpr double kOneSidedBridgeMm = 1500.0;
constexpr double kJoinTolMm = 60.0;
constexpr double kDefaultAxialThicknessMm = 200.0;

bool containsAny(const QString &upper, std::initializer_list<const char *> tokens)
{
    for (const char *t : tokens) {
        if (upper.contains(QString::fromUtf8(t))) return true;
    }
    return false;
}

struct Pt
{
    double x = 0.0;
    double y = 0.0;
};

struct Span
{
    double a = 0.0;
    double b = 0.0;
    double len() const { return b - a; }
};

struct WallSegment
{
    Pt a;
    Pt b;
    QString layer;
};

/// Отметка двери или окна: блок, дуга открывания либо графика на слое проёмов.
struct OpeningHint
{
    QString kind; // door | window
    QString mark;
    Pt center;
    AiRectMm box;
    double widthMm = 0.0;  // из атрибутов или имени; 0 = определить по геометрии
    double heightMm = 0.0;
    double sillMm = -1.0;
    QString swing;
    bool fromBlock = false;
    bool kindOnly = false; // графика слоя: подсказывает вид разрыва, сама проём не создаёт
};

struct DetectedOpening
{
    Span at; // вдоль стены от p1, мм
    QString kind;
    QString mark;
    double heightMm = 0.0;
    double sillMm = -1.0;
    QString swing;
    bool fromGap = false;
};

struct DetectedWall
{
    Pt p1;
    Pt p2;
    double thicknessMm = 0.0;
    QString layer;
    bool axial = false;
    QList<DetectedOpening> openings;

    double lengthMm() const { return std::hypot(p2.x - p1.x, p2.y - p1.y); }
    Pt dir() const
    {
        const double l = std::max(lengthMm(), 1e-9);
        return Pt{(p2.x - p1.x) / l, (p2.y - p1.y) / l};
    }
    double along(const Pt &p) const
    {
        const Pt d = dir();
        return (p.x - p1.x) * d.x + (p.y - p1.y) * d.y;
    }
    double offAxis(const Pt &p) const
    {
        const Pt d = dir();
        return std::abs(-(p.x - p1.x) * d.y + (p.y - p1.y) * d.x);
    }
};

void normalizeSpans(QList<Span> &spans, double joinTol)
{
    std::sort(spans.begin(), spans.end(), [](const Span &l, const Span &r) { return l.a < r.a; });
    QList<Span> out;
    for (const Span &s : spans) {
        if (s.len() <= 0.0) continue;
        if (!out.isEmpty() && s.a <= out.last().b + joinTol) {
            out.last().b = std::max(out.last().b, s.b);
        } else {
            out.append(s);
        }
    }
    spans = out;
}

QList<Span> intersectSpans(const QList<Span> &l, const QList<Span> &r)
{
    QList<Span> out;
    for (int i = 0, j = 0; i < l.size() && j < r.size();) {
        const Span s{std::max(l[i].a, r[j].a), std::min(l[i].b, r[j].b)};
        if (s.len() > 0.0) out.append(s);
        if (l[i].b < r[j].b) ++i; else ++j;
    }
    return out;
}

QList<Span> subtractSpans(const QList<Span> &from, const QList<Span> &cut)
{
    QList<Span> out;
    for (Span s : from) {
        for (const Span &c : cut) {
            if (c.b <= s.a || c.a >= s.b) continue;
            if (c.a > s.a) out.append(Span{s.a, c.a});
            s.a = std::max(s.a, c.b);
            if (s.a >= s.b) break;
        }
        if (s.len() > 0.0) out.append(s);
    }
    return out;
}

double spansLength(const QList<Span> &spans)
{
    double sum = 0.0;
    for (const Span &s : spans) sum += s.len();
    return sum;
}

double coveredShare(const QList<Span> &spans, const Span &within)
{
    return within.len() > 0.0 ? spansLength(intersectSpans(spans, {within})) / within.len() : 0.0;
}

/// Прямая, на которой лежат отрезки одной грани стены, с занятыми участками.
struct WallTrack
{
    Pt d;
    Pt n;
    double c = 0.0;
    QList<Span> spans;
    QList<Span> usedPlus;  // участки, уже спаренные со стороны +n
    QList<Span> usedMinus;
    QString layer;
};

QList<WallTrack> buildWallTracks(QList<WallSegment> segs)
{
    auto segLen = [](const WallSegment &s) { return std::hypot(s.b.x - s.a.x, s.b.y - s.a.y); };
    std::stable_sort(segs.begin(), segs.end(),
                     [&](const WallSegment &l, const WallSegment &r) { return segLen(l) > segLen(r); });
    QList<WallTrack> tracks;
    for (const WallSegment &s : segs) {
        const double len = segLen(s);
        if (len < 20.0) continue;
        Pt d{(s.b.x - s.a.x) / len, (s.b.y - s.a.y) / len};
        // Антипараллельные линии равноправны; порог 0.01 держит почти вертикальные грани сонаправленными.
        if (d.x < -0.01 || (std::abs(d.x) <= 0.01 && d.y < 0.0)) d = Pt{-d.x, -d.y};
        WallTrack *host = nullptr;
        for (WallTrack &t : tracks) {
            if (std::abs(t.d.x * d.y - t.d.y * d.x) > 0.02) continue;
            if (std::abs(t.n.x * s.a.x + t.n.y * s.a.y - t.c) <= 1.5 &&
                std::abs(t.n.x * s.b.x + t.n.y * s.b.y - t.c) <= 1.5) {
                host = &t;
                break;
            }
        }
        if (!host) {
            WallTrack t;
            t.d = d;
            t.n = Pt{-d.y, d.x};
            t.c = t.n.x * s.a.x + t.n.y * s.a.y;
            t.layer = s.layer;
            tracks.append(t);
            host = &tracks.last();
        }
        const double ta = host->d.x * s.a.x + host->d.y * s.a.y;
        const double tb = host->d.x * s.b.x + host->d.y * s.b.y;
        host->spans.append(Span{std::min(ta, tb), std::max(ta, tb)});
    }
    for (WallTrack &t : tracks) normalizeSpans(t.spans, 1.0);
    return tracks;
}

struct WallPair
{
    int a = -1;
    int b = -1;
    double gap = 0.0;    // со знаком: положение грани b вдоль нормали a
    double score = 0.0;
    QList<Span> solids;
};

Pt wallPairPoint(const WallTrack &t, double along, double off)
{
    return Pt{t.d.x * along + t.n.x * (t.c + off), t.d.y * along + t.n.y * (t.c + off)};
}

/// Прямой участок стены до разбиения на проёмы; используется для узлов пересечения.
struct WallBand
{
    int pair = -1;
    Pt p1;
    Pt p2;
    double thicknessMm = 0.0;
};

bool pointInsideBand(const WallBand &w, const Pt &p, double alongTol, double acrossTol)
{
    const double len = std::hypot(w.p2.x - w.p1.x, w.p2.y - w.p1.y);
    if (len < 1e-6) return false;
    const Pt d{(w.p2.x - w.p1.x) / len, (w.p2.y - w.p1.y) / len};
    const double t = (p.x - w.p1.x) * d.x + (p.y - w.p1.y) * d.y;
    const double o = std::abs(-(p.x - w.p1.x) * d.y + (p.y - w.p1.y) * d.x);
    return t >= -alongTol && t <= len + alongTol && o <= w.thicknessMm * 0.5 + acrossTol;
}

QList<WallPair> pairWallTracks(QList<WallTrack> &tracks)
{
    // Участки грани b в координатах грани a (направления почти совпадают).
    auto spansOnto = [&](const WallTrack &a, const WallTrack &b) {
        QList<Span> out;
        for (const Span &s : b.spans) {
            const Pt p = wallPairPoint(b, s.a, 0.0);
            const Pt q = wallPairPoint(b, s.b, 0.0);
            const double t0 = a.d.x * p.x + a.d.y * p.y;
            const double t1 = a.d.x * q.x + a.d.y * q.y;
            out.append(Span{std::min(t0, t1), std::max(t0, t1)});
        }
        return out;
    };

    QList<WallPair> candidates;
    for (int i = 0; i < tracks.size(); ++i) {
        for (int j = i + 1; j < tracks.size(); ++j) {
            const WallTrack &a = tracks[i];
            const WallTrack &b = tracks[j];
            if (std::abs(a.d.x * b.d.y - a.d.y * b.d.x) > 0.006) continue;
            const QList<Span> bs = spansOnto(a, b);
            const QList<Span> common = intersectSpans(a.spans, bs);
            if (common.isEmpty()) continue;
            const double mid = (common.first().a + common.last().b) * 0.5;
            const Pt base = wallPairPoint(a, mid, 0.0);
            const double cosA = b.n.x * a.n.x + b.n.y * a.n.y;
            const double gap = (b.c - (b.n.x * base.x + b.n.y * base.y)) * (cosA >= 0.0 ? 1.0 : -1.0);
            if (std::abs(gap) < kWallGapMinMm - 0.5 || std::abs(gap) > kWallGapMaxMm + 0.5) continue;
            const double total = spansLength(common);
            if (total < std::abs(gap)) continue; // торцы простенков, а не грани
            candidates.append(WallPair{i, j, gap, total / std::abs(gap), {}});
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const WallPair &l, const WallPair &r) { return l.score > r.score; });

    QList<WallPair> accepted;
    QList<WallBand> bands;
    for (WallPair cand : candidates) {
        WallTrack &a = tracks[cand.a];
        WallTrack &b = tracks[cand.b];
        // Участки пар хранятся в координатах своей грани; углы между гранями < 0.35°.
        const bool bSameDir = a.n.x * b.n.x + a.n.y * b.n.y > 0.0;
        QList<Span> &aFacing = cand.gap > 0.0 ? a.usedPlus : a.usedMinus;
        QList<Span> &aBack = cand.gap > 0.0 ? a.usedMinus : a.usedPlus;
        const bool bPlusFacesA = bSameDir ? cand.gap < 0.0 : cand.gap > 0.0;
        QList<Span> &bFacing = bPlusFacesA ? b.usedPlus : b.usedMinus;
        QList<Span> &bBack = bPlusFacesA ? b.usedMinus : b.usedPlus;

        QList<Span> solids = intersectSpans(a.spans, spansOnto(a, b));
        solids = subtractSpans(solids, aFacing);
        solids = subtractSpans(solids, bFacing);
        // Обе грани уже принадлежат другим стенам: между ними коридор, а не стена.
        solids = subtractSpans(solids, intersectSpans(aBack, bBack));
        QList<Span> kept;
        for (const Span &s : solids) {
            if (s.len() < 20.0) continue;
            const Pt from = wallPairPoint(a, s.a, cand.gap * 0.5);
            const Pt to = wallPairPoint(a, s.b, cand.gap * 0.5);
            bool inside = false;
            for (const WallBand &w : bands) {
                if (pointInsideBand(w, from, 0.0, 2.0) && pointInsideBand(w, to, 0.0, 2.0)) {
                    inside = true;
                    break;
                }
            }
            if (!inside) kept.append(s);
        }
        if (kept.isEmpty() || spansLength(kept) < std::abs(cand.gap) * 0.9) continue;
        for (const Span &s : kept) {
            aFacing.append(s);
            bFacing.append(s);
        }
        normalizeSpans(aFacing, 0.5);
        normalizeSpans(bFacing, 0.5);
        cand.solids = kept;
        // Полоса стены вместе с будущими проёмами: торцы откосов внутри неё стенами не считаются.
        Span run = kept.first();
        for (int k = 1; k <= kept.size(); ++k) {
            if (k < kept.size() && kept[k].a - run.b <= kOpeningMaxMm) {
                run.b = kept[k].b;
                continue;
            }
            bands.append(WallBand{static_cast<int>(accepted.size()),
                                  wallPairPoint(a, run.a, cand.gap * 0.5),
                                  wallPairPoint(a, run.b, cand.gap * 0.5), std::abs(cand.gap)});
            if (k < kept.size()) run = kept[k];
        }
        accepted.append(cand);
    }
    return accepted;
}

bool thicknessFromLayerName(const QString &layer, double &thicknessOut)
{
    static const QRegularExpression re(QStringLiteral("(?<!\\d)(\\d{2,3})(?!\\d)"));
    const QRegularExpressionMatch m = re.match(layer);
    if (m.hasMatch()) {
        const double t = m.captured(1).toDouble();
        if (t >= 50.0 && t <= 800.0) {
            thicknessOut = t;
            return true;
        }
    }
    return false;
}

bool isWallAnnotationLayer(const QString &layer)
{
    return containsAny(layer.toUpper(), {"HATCH", "ШТРИХ", "DIM", "РАЗМ", "ОТДЕЛ", "PATT", "TEXT", "ТЕКСТ", "ЗАЛИВ"});
}

/// Сводит концы осей в угловых и Т-образных узлах в точку пересечения осей.
void joinWallCorners(QList<DetectedWall> &walls)
{
    const QList<DetectedWall> src = walls;
    for (int i = 0; i < src.size(); ++i) {
        const DetectedWall &w = src[i];
        const Pt d = w.dir();
        for (int end = 0; end < 2; ++end) {
            const Pt e = end == 0 ? w.p1 : w.p2;
            const Pt out = end == 0 ? Pt{-d.x, -d.y} : d;
            double best = std::numeric_limits<double>::max();
            Pt bestPt = e;
            for (int j = 0; j < src.size(); ++j) {
                if (j == i) continue;
                const DetectedWall &v = src[j];
                const Pt vd = v.dir();
                const double cross = out.x * vd.y - out.y * vd.x;
                if (std::abs(cross) < 0.17) continue;
                const double sinA = std::abs(cross);
                const double cotA = std::abs(out.x * vd.x + out.y * vd.y) / sinA;
                const double rx = v.p1.x - e.x;
                const double ry = v.p1.y - e.y;
                const double s = (rx * vd.y - ry * vd.x) / cross;
                const double t = (rx * out.y - ry * out.x) / cross;
                const double reachW = v.thicknessMm * 0.5 / sinA + w.thicknessMm * 0.5 * cotA + kJoinTolMm;
                const double reachV = w.thicknessMm * 0.5 / sinA + v.thicknessMm * 0.5 * cotA + kJoinTolMm;
                if (std::abs(s) > reachW || t < -reachV || t > v.lengthMm() + reachV) continue;
                if (std::abs(s) < best) {
                    best = std::abs(s);
                    bestPt = Pt{e.x + out.x * s, e.y + out.y * s};
                }
            }
            if (best < std::numeric_limits<double>::max()) {
                const double shift = end == 0 ? -((bestPt.x - e.x) * d.x + (bestPt.y - e.y) * d.y) : 0.0;
                (end == 0 ? walls[i].p1 : walls[i].p2) = bestPt;
                for (DetectedOpening &o : walls[i].openings) {
                    o.at.a += shift;
                    o.at.b += shift;
                }
            }
        }
    }
}

/// Стены из граней на слоях стен. axisWalls: готовые оси с известной толщиной.
QList<DetectedWall> detectWalls(const QList<WallSegment> &segments,
                                const QList<DetectedWall> &axisWalls,
                                const QList<OpeningHint> &hints,
                                QStringList &warnings)
{
    QList<WallTrack> tracks = buildWallTracks(segments);
    const QList<WallPair> pairs = pairWallTracks(tracks);

    QList<WallBand> bands;
    for (int pi = 0; pi < pairs.size(); ++pi) {
        for (const Span &s : pairs[pi].solids) {
            const WallTrack &t = tracks[pairs[pi].a];
            bands.append(WallBand{pi, wallPairPoint(t, s.a, pairs[pi].gap * 0.5),
                                  wallPairPoint(t, s.b, pairs[pi].gap * 0.5), std::abs(pairs[pi].gap)});
        }
    }

    // Разрыв образован телом поперечной стены (крестовой узел).
    auto crossedByWall = [&](int pi, const Pt &mid, double width) {
        const Pt d = tracks[pairs[pi].a].d;
        for (const WallBand &w : bands) {
            if (w.pair == pi) continue;
            const double len = std::hypot(w.p2.x - w.p1.x, w.p2.y - w.p1.y);
            const double sinA = std::abs(d.x * (w.p2.y - w.p1.y) - d.y * (w.p2.x - w.p1.x)) / std::max(len, 1e-9);
            if (sinA < 0.17 || std::abs(w.thicknessMm / sinA - width) > 25.0) continue;
            if (pointInsideBand(w, mid, std::abs(pairs[pi].gap) + kJoinTolMm, kJoinTolMm - w.thicknessMm * 0.5)) return true;
        }
        return false;
    };
    // Край разрыва лежит на грани поперечной стены, тело которой находится со стороны side.
    auto endsAtWall = [&](int pi, const Pt &edge, const Pt &side) {
        for (const WallBand &w : bands) {
            if (w.pair == pi) continue;
            const double len = std::hypot(w.p2.x - w.p1.x, w.p2.y - w.p1.y);
            const Pt vd{(w.p2.x - w.p1.x) / std::max(len, 1e-9), (w.p2.y - w.p1.y) / std::max(len, 1e-9)};
            if (std::abs(side.x * vd.y - side.y * vd.x) < 0.17) continue;
            const Pt body{edge.x + side.x * 10.0, edge.y + side.y * 10.0};
            const Pt free{edge.x - side.x * 10.0, edge.y - side.y * 10.0};
            const double reach = std::abs(pairs[pi].gap) + kJoinTolMm;
            if (pointInsideBand(w, body, reach, 0.0) && !pointInsideBand(w, free, reach, 0.0)) return true;
        }
        return false;
    };

    QList<DetectedWall> out;
    for (int pi = 0; pi < pairs.size(); ++pi) {
        const WallPair &pr = pairs[pi];
        const WallTrack &a = tracks[pr.a];
        QList<Span> bSpans;
        for (const Span &s : tracks[pr.b].spans) {
            const Pt p = wallPairPoint(tracks[pr.b], s.a, 0.0);
            const Pt q = wallPairPoint(tracks[pr.b], s.b, 0.0);
            const double t0 = a.d.x * p.x + a.d.y * p.y;
            const double t1 = a.d.x * q.x + a.d.y * q.y;
            bSpans.append(Span{std::min(t0, t1), std::max(t0, t1)});
        }
        normalizeSpans(bSpans, 1.0);

        auto hintInside = [&](const Span &g) {
            for (const OpeningHint &h : hints) {
                const double t = a.d.x * h.center.x + a.d.y * h.center.y;
                const double o = std::abs(a.n.x * h.center.x + a.n.y * h.center.y - a.c - pr.gap * 0.5);
                if (t > g.a && t < g.b && o <= std::abs(pr.gap) + g.len()) return true;
            }
            return false;
        };

        QList<QPair<Span, QList<Span>>> runs; // участок стены и разрывы-проёмы в нём
        for (const Span &s : pr.solids) {
            if (runs.isEmpty()) {
                runs.append({s, {}});
                continue;
            }
            QPair<Span, QList<Span>> &run = runs.last();
            const Span g{run.first.b, s.a};
            const double covA = coveredShare(a.spans, g);
            const double covB = coveredShare(bSpans, g);
            const Pt mid = wallPairPoint(a, (g.a + g.b) * 0.5, pr.gap * 0.5);
            bool merge = false;
            bool opening = false;
            if (g.len() <= 1.0) {
                merge = true;
            } else if (covA > 0.9 && covB > 0.9) {
                merge = false; // обе грани есть, но заняты другой стеной
            } else if (covA > 0.9 || covB > 0.9) {
                merge = g.len() <= kOneSidedBridgeMm; // примыкание поперечной стены или ниша
            } else if (g.len() < kOpeningMinMm || crossedByWall(pi, mid, g.len())) {
                merge = true;
            } else if (hintInside(g)) {
                merge = opening = g.len() <= kOpeningMaxMarkedMm;
            } else if (g.len() <= kOpeningMaxMm) {
                // Стена упирается в поперечную и продолжается за ней: между ними коридор, а не проём.
                const Pt ga = wallPairPoint(a, g.a, pr.gap * 0.5);
                const Pt gb = wallPairPoint(a, g.b, pr.gap * 0.5);
                const Pt back{-a.d.x, -a.d.y};
                const bool corridor = endsAtWall(pi, ga, a.d) || endsAtWall(pi, gb, back) ||
                                      (endsAtWall(pi, ga, back) && endsAtWall(pi, gb, a.d));
                merge = opening = !corridor;
            }
            if (!merge) {
                runs.append({s, {}});
                continue;
            }
            if (opening) run.second.append(g);
            run.first.b = s.b;
        }

        for (const auto &run : runs) {
            DetectedWall w;
            w.p1 = wallPairPoint(a, run.first.a, pr.gap * 0.5);
            w.p2 = wallPairPoint(a, run.first.b, pr.gap * 0.5);
            w.thicknessMm = std::round(std::abs(pr.gap) * 10.0) / 10.0;
            w.layer = a.layer;
            for (const Span &g : run.second) {
                DetectedOpening o;
                o.at = Span{g.a - run.first.a, g.b - run.first.a};
                o.fromGap = true;
                w.openings.append(o);
            }
            if (w.lengthMm() >= 100.0) out.append(w);
        }
    }

    // Осевые стены: слой, на котором нет ни одной пары граней, вычерчен одной линией.
    QSet<QString> pairedLayers;
    for (const WallPair &pr : pairs) {
        pairedLayers.insert(normKey(tracks[pr.a].layer));
        pairedLayers.insert(normKey(tracks[pr.b].layer));
    }
    int assumedAxial = 0;
    for (const WallTrack &t : tracks) {
        if (pairedLayers.contains(normKey(t.layer)) || isWallAnnotationLayer(t.layer)) continue;
        double thick = kDefaultAxialThicknessMm;
        const bool known = thicknessFromLayerName(t.layer, thick);
        if (!known && !pairs.isEmpty()) continue; // рядом с двойными линиями одиночные без толщины не стены
        for (const Span &s : t.spans) {
            if (s.len() < 300.0) continue;
            DetectedWall w;
            w.p1 = wallPairPoint(t, s.a, 0.0);
            w.p2 = wallPairPoint(t, s.b, 0.0);
            w.thicknessMm = thick;
            w.layer = t.layer;
            w.axial = true;
            out.append(w);
            if (!known) ++assumedAxial;
        }
    }
    if (assumedAxial > 0) {
        warnings.append(QStringLiteral("Стены начерчены одной осевой линией (%1 шт.): толщина на чертеже не задана, принята %2 мм.")
                            .arg(assumedAxial).arg(kDefaultAxialThicknessMm, 0, 'f', 0));
    }

    // Готовые оси (замкнутые прямоугольники, наклонные стены из C#) без дублей.
    for (const DetectedWall &ax : axisWalls) {
        const Pt m{(ax.p1.x + ax.p2.x) * 0.5, (ax.p1.y + ax.p2.y) * 0.5};
        bool dup = false;
        for (const DetectedWall &w : out) {
            const Pt da = ax.dir();
            const Pt dw = w.dir();
            const double t = w.along(m);
            if (std::abs(da.x * dw.y - da.y * dw.x) < 0.05 && t > -1.0 && t < w.lengthMm() + 1.0 &&
                w.offAxis(m) <= std::max(w.thicknessMm, ax.thicknessMm) * 0.5) {
                dup = true;
                break;
            }
        }
        if (!dup) out.append(ax);
    }
    joinWallCorners(out);
    return out;
}

/// Размещает двери и окна на стенах: разрыв граней задаёт точную ширину, блок или дуга задаёт вид и марку.
void placeOpenings(QList<DetectedWall> &walls, const QList<OpeningHint> &hints, QStringList &warnings)
{
    int unplaced = 0;
    for (const OpeningHint &h : hints) {
        // Размеры блока вдоль и поперёк стены по габаритам вставки.
        auto extentAlong = [&](const DetectedWall &w) {
            const Pt d = w.dir();
            const double bw = h.box.maxX - h.box.minX;
            const double bh = h.box.maxY - h.box.minY;
            const double c = std::abs(d.x);
            const double s = std::abs(d.y);
            const double det = c * c - s * s;
            if (std::abs(det) < 0.2) return std::max(0.0, std::hypot(bw, bh) - w.thicknessMm);
            return std::max(0.0, (bw * c - bh * s) / det);
        };
        int best = -1;
        int bestGap = -1;
        double bestDist = std::numeric_limits<double>::max();
        for (int i = 0; i < walls.size(); ++i) {
            const DetectedWall &w = walls[i];
            const double t = w.along(h.center);
            const double dist = w.offAxis(h.center);
            if (t < 0.0 || t > w.lengthMm()) continue;
            const double ext = h.widthMm > 0.0 ? h.widthMm : extentAlong(w);
            const Pt d = w.dir();
            const double boxReach = std::abs(d.y) * (h.box.maxX - h.box.minX) * 0.5 +
                                    std::abs(d.x) * (h.box.maxY - h.box.minY) * 0.5;
            // Центр блока на стене либо полотно двери касается стены (центр смещён на половину створки).
            const bool onWall = dist <= w.thicknessMm;
            const bool touches = dist <= boxReach + w.thicknessMm * 0.5 && dist <= ext * 0.75 + w.thicknessMm;
            if (!onWall && !touches) continue;
            int gapIdx = -1;
            for (int g = 0; g < w.openings.size(); ++g) {
                if (w.openings[g].fromGap && t > w.openings[g].at.a - 1.0 && t < w.openings[g].at.b + 1.0) gapIdx = g;
            }
            const bool better = (gapIdx >= 0) != (bestGap >= 0) ? gapIdx >= 0 : dist < bestDist;
            if (better) {
                best = i;
                bestGap = gapIdx;
                bestDist = dist;
            }
        }
        if (best < 0) {
            if (h.fromBlock) ++unplaced;
            continue;
        }
        DetectedWall &w = walls[best];
        if (h.kindOnly && bestGap < 0) continue;
        if (bestGap >= 0) {
            DetectedOpening &o = w.openings[bestGap];
            if (o.kind.isEmpty() || h.fromBlock) {
                o.kind = h.kind;
                if (!h.mark.isEmpty()) o.mark = h.mark;
                if (h.heightMm > 0.0) o.heightMm = h.heightMm;
                if (h.sillMm >= 0.0) o.sillMm = h.sillMm;
                if (!h.swing.isEmpty()) o.swing = h.swing;
            }
            continue;
        }
        const double width = h.widthMm > 0.0 ? h.widthMm : extentAlong(w);
        if (width < 200.0 || width > kOpeningMaxMarkedMm) {
            if (h.fromBlock) ++unplaced;
            continue;
        }
        const double t = w.along(h.center);
        DetectedOpening o;
        o.at = Span{t - width * 0.5, t + width * 0.5};
        bool overlaps = false;
        for (const DetectedOpening &e : w.openings) {
            if (o.at.a < e.at.b && o.at.b > e.at.a) overlaps = true;
        }
        if (overlaps) continue; // дуга и блок одной двери
        o.kind = h.kind;
        o.mark = h.mark;
        o.heightMm = h.heightMm;
        o.sillMm = h.sillMm;
        o.swing = h.swing;
        w.openings.append(o);
    }
    if (unplaced > 0) {
        warnings.append(QStringLiteral("Блоки дверей/окон без стены-основы: %1 шт.; проёмы для них не созданы.").arg(unplaced));
    }
    int unknownKind = 0;
    for (DetectedWall &w : walls) {
        for (DetectedOpening &o : w.openings) {
            if (o.kind.isEmpty()) {
                o.kind = QStringLiteral("door");
                ++unknownKind;
            }
        }
        std::sort(w.openings.begin(), w.openings.end(),
                  [](const DetectedOpening &l, const DetectedOpening &r) { return l.at.a < r.at.a; });
    }
    if (unknownKind > 0) {
        warnings.append(QStringLiteral("Разрывы двойных линий без блока и графики проёма: %1 шт.; приняты как дверные проёмы.").arg(unknownKind));
    }
}

QString openingKindFromName(const QString &name)
{
    const QString u = name.toUpper();
    if (containsAny(u, {"ДВЕР", "DOOR", "ВОРОТ", "GATE", "ДВ-", "ДВ_", "DS-", "DR_"})) return QStringLiteral("door");
    if (containsAny(u, {"ОКН", "WINDOW", "WIN_", "WIN-", "ОК-", "ОК_", "GLAZ", "ВИТРАЖ"})) return QStringLiteral("window");
    return QString();
}

double openingSizeFromText(const QString &raw)
{
    static const QRegularExpression re(QStringLiteral("\\d+(?:[.,]\\d+)?"));
    const QRegularExpressionMatch m = re.match(raw);
    if (!m.hasMatch()) return 0.0;
    const double v = m.captured(0).replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
    return v > 0.0 && v < 10.0 ? v * 1000.0 : v; // 0,9 м -> 900 мм
}

/// Ширина и высота из атрибутов блока, затем из имени («Дверь_900x2100», «ДГ 21-9»).
void readOpeningSizes(const QString &blockName, const QJsonObject &attrs, OpeningHint &h)
{
    for (auto it = attrs.begin(); it != attrs.end(); ++it) {
        const QString tag = it.key().trimmed().toUpper();
        const QString val = it.value().toVariant().toString().trimmed();
        if (val.isEmpty()) continue;
        const double num = openingSizeFromText(val);
        if (tag == QLatin1String("W") || tag == QLatin1String("B") || containsAny(tag, {"WIDTH", "ШИРИН"})) {
            if (num >= 200.0 && num <= kOpeningMaxMarkedMm) h.widthMm = num;
        } else if (containsAny(tag, {"SILL", "ПОДОКОН", "НИЗ"})) {
            if (num >= 0.0 && num <= 3000.0) h.sillMm = num;
        } else if (tag == QLatin1String("H") || containsAny(tag, {"HEIGHT", "ВЫСОТ"})) {
            if (num >= 300.0 && num <= 6000.0) h.heightMm = num;
        } else if (containsAny(tag, {"MARK", "МАРК", "ПОЗ"})) {
            h.mark = val.left(32);
        }
    }
    static const QRegularExpression reSize(QStringLiteral("(?<!\\d)(\\d{3,4})\\s*[xXхХ×*]\\s*(\\d{3,4})(?!\\d)"));
    static const QRegularExpression reGost(QStringLiteral("(?<!\\d)(\\d{2})-(\\d{1,2})(?!\\d)"));
    static const QRegularExpression reSingle(QStringLiteral("(?<!\\d)(\\d{3,4})(?!\\d)"));
    double w = 0.0;
    double hgt = 0.0;
    QRegularExpressionMatch m = reSize.match(blockName);
    if (m.hasMatch()) {
        w = m.captured(1).toDouble();
        hgt = m.captured(2).toDouble();
        if (h.kind == QLatin1String("door") && w > hgt && hgt >= 500.0 && hgt <= 1500.0) std::swap(w, hgt);
    } else if ((m = reGost.match(blockName)).hasMatch()) {
        hgt = m.captured(1).toDouble() * 100.0;
        w = m.captured(2).toDouble() * 100.0;
        if (w < 500.0 || hgt < 500.0) w = hgt = 0.0;
    } else if ((m = reSingle.match(blockName)).hasMatch()) {
        w = m.captured(1).toDouble();
    }
    if (h.widthMm <= 0.0 && w >= 400.0 && w <= kOpeningMaxMarkedMm) h.widthMm = w;
    if (h.heightMm <= 0.0 && hgt >= 300.0 && hgt <= 6000.0) h.heightMm = hgt;
}

bool jsonPoint(const QJsonValue &v, Pt &out)
{
    const QJsonArray a = v.toArray();
    if (a.size() < 2 || !a.at(0).isDouble() || !a.at(1).isDouble()) return false;
    out = Pt{a.at(0).toDouble(), a.at(1).toDouble()};
    return std::isfinite(out.x) && std::isfinite(out.y);
}

bool jsonBox(const QJsonValue &v, AiRectMm &out)
{
    const QJsonArray a = v.toArray();
    if (a.size() < 4) return false;
    out = AiRectMm{a.at(0).toDouble(), a.at(1).toDouble(), a.at(2).toDouble(), a.at(3).toDouble()};
    return out.maxX >= out.minX && out.maxY >= out.minY;
}

bool isModelLayout(const QString &layout)
{
    return layout.isEmpty() || layout.contains(QLatin1String("model"), Qt::CaseInsensitive) ||
           layout.contains(QStringLiteral("модель"), Qt::CaseInsensitive);
}

/// Полный разбор стен и проёмов одного листа. Пустой результат: слоёв стен на листе нет.
QList<DetectedWall> wallsFromPayload(const QJsonObject &payload, QStringList &warnings)
{
    QList<WallSegment> segs;
    QList<DetectedWall> axisWalls;
    QSet<QString> polyHandles;
    const QJsonArray polys = payload.value(QStringLiteral("wall_polylines")).toArray();
    for (const QJsonValue &pv : polys) {
        const QJsonObject po = pv.toObject();
        const QJsonArray verts = po.value(QStringLiteral("vertices")).toArray();
        const bool closed = po.value(QStringLiteral("closed")).toBool();
        if (verts.size() < 2) continue;
        polyHandles.insert(normKey(po.value(QStringLiteral("handle")).toString()));
        const int edges = closed ? verts.size() : verts.size() - 1;
        for (int i = 0; i < edges; ++i) {
            WallSegment s;
            s.layer = po.value(QStringLiteral("layer")).toString();
            if (jsonPoint(verts.at(i), s.a) && jsonPoint(verts.at((i + 1) % verts.size()), s.b)) segs.append(s);
        }
    }
    int oversized = 0;
    for (const QJsonValue &wv : payload.value(QStringLiteral("walls_raw")).toArray()) {
        const QJsonObject wo = wv.toObject();
        const QString handle = normKey(wo.value(QStringLiteral("handle")).toString().section(QLatin1Char(':'), 0, 0));
        if (polyHandles.contains(handle)) continue; // точные вершины уже учтены
        WallSegment s;
        s.layer = wo.value(QStringLiteral("layer")).toString();
        if (!jsonPoint(wo.value(QStringLiteral("p1")), s.a) || !jsonPoint(wo.value(QStringLiteral("p2")), s.b)) continue;
        const double thick = wo.value(QStringLiteral("thickness_mm")).toDouble(0.0);
        if (thick > 0.0) {
            if (thick > kWallGapMaxMm) {
                ++oversized;
                continue;
            }
            DetectedWall w;
            w.p1 = s.a;
            w.p2 = s.b;
            w.thicknessMm = std::max(50.0, thick);
            w.layer = s.layer;
            axisWalls.append(w);
        } else {
            segs.append(s);
        }
    }
    if (oversized > 0) {
        warnings.append(QStringLiteral("Замкнутые контуры на слое стен без точных вершин пропущены: %1 шт.").arg(oversized));
    }
    // Тонкие перегородки (50..80 мм) и пары, найденные только модулем DWG.
    for (const QJsonValue &wv : payload.value(QStringLiteral("walls")).toArray()) {
        const QJsonObject wo = wv.toObject();
        DetectedWall w;
        w.thicknessMm = wo.value(QStringLiteral("thickness_mm")).toDouble(kDefaultAxialThicknessMm);
        w.layer = wo.value(QStringLiteral("layer")).toString();
        if (!jsonPoint(wo.value(QStringLiteral("p1")), w.p1) || !jsonPoint(wo.value(QStringLiteral("p2")), w.p2)) continue;
        if (w.lengthMm() < 150.0) continue;
        if (segs.isEmpty() || w.thicknessMm < kWallGapMinMm) axisWalls.append(w);
    }
    if (segs.isEmpty() && axisWalls.isEmpty()) return {};

    // Габариты блоков проёмов без подписей-атрибутов: текст марки рядом с дверью смещает центр вставки.
    QHash<QString, AiRectMm> insertBoxes;
    for (const QJsonValue &gv : payload.value(QStringLiteral("opening_block_geometry")).toArray()) {
        const QJsonObject go = gv.toObject();
        AiRectMm b;
        if (!jsonBox(go.value(QStringLiteral("bbox")), b)) continue;
        const QString root = normKey(go.value(QStringLiteral("root_handle")).toString());
        const auto it = insertBoxes.find(root);
        if (it == insertBoxes.end()) insertBoxes.insert(root, b);
        else *it = AiRectMm{std::min(it->minX, b.minX), std::min(it->minY, b.minY), std::max(it->maxX, b.maxX), std::max(it->maxY, b.maxY)};
    }

    QList<OpeningHint> hints;
    const bool haveInsertRows = payload.contains(QStringLiteral("insert_rows"));
    for (const QJsonValue &rv : payload.value(QStringLiteral("insert_rows")).toArray()) {
        const QJsonObject row = rv.toObject();
        if (!isModelLayout(row.value(QStringLiteral("layout")).toString())) continue;
        const QString name = row.value(QStringLiteral("block_name")).toString();
        OpeningHint h;
        h.kind = openingKindFromName(name);
        if (h.kind.isEmpty()) h.kind = openingKindFromName(row.value(QStringLiteral("layer")).toString());
        if (h.kind.isEmpty() || !row.value(QStringLiteral("center_x")).isDouble()) continue;
        h.fromBlock = true;
        h.box = AiRectMm{row.value(QStringLiteral("min_x")).toDouble(), row.value(QStringLiteral("min_y")).toDouble(),
                         row.value(QStringLiteral("max_x")).toDouble(), row.value(QStringLiteral("max_y")).toDouble()};
        h.box = insertBoxes.value(normKey(row.value(QStringLiteral("handle")).toString()), h.box);
        h.center = Pt{(h.box.minX + h.box.maxX) * 0.5, (h.box.minY + h.box.maxY) * 0.5};
        const QJsonValue av = row.value(QStringLiteral("attributes"));
        const QJsonObject attrs = av.isObject() ? av.toObject()
                                                : QJsonDocument::fromJson(av.toString().toUtf8()).object();
        readOpeningSizes(name, attrs, h);
        hints.append(h);
    }
    // Графика на слоях дверей и окон уточняет вид разрыва.
    QHash<QString, AiRectMm> markBoxes;
    for (const QJsonValue &mv : payload.value(QStringLiteral("opening_marks")).toArray()) {
        const QJsonObject mo = mv.toObject();
        OpeningHint h;
        h.kind = openingKindFromName(mo.value(QStringLiteral("layer")).toString());
        if (h.kind.isEmpty() || !jsonBox(mo.value(QStringLiteral("bbox")), h.box)) continue;
        h.center = Pt{(h.box.minX + h.box.maxX) * 0.5, (h.box.minY + h.box.maxY) * 0.5};
        h.kindOnly = true;
        markBoxes.insert(normKey(mo.value(QStringLiteral("handle")).toString()), h.box);
        hints.append(h);
    }
    // Дуги открывания, привязанные модулем DWG к его собственному списку стен.
    QHash<QString, DetectedWall> coreWalls;
    for (const QJsonValue &wv : payload.value(QStringLiteral("walls")).toArray()) {
        const QJsonObject wo = wv.toObject();
        DetectedWall w;
        if (jsonPoint(wo.value(QStringLiteral("p1")), w.p1) && jsonPoint(wo.value(QStringLiteral("p2")), w.p2)) {
            coreWalls.insert(wo.value(QStringLiteral("id")).toString(), w);
        }
    }
    for (const QJsonValue &ov : payload.value(QStringLiteral("openings")).toArray()) {
        const QJsonObject oo = ov.toObject();
        const QString srcHandle = oo.value(QStringLiteral("source_handle")).toString();
        // Модуль DWG ставит блоки по точке вставки с типовой шириной; точные габариты уже получены выше.
        if (haveInsertRows && srcHandle.contains(QLatin1Char('#'))) continue;
        const auto host = coreWalls.constFind(oo.value(QStringLiteral("host_wall_id")).toString());
        if (host == coreWalls.constEnd()) continue;
        OpeningHint h;
        h.kind = oo.value(QStringLiteral("kind")).toString().toLower() == QLatin1String("window")
            ? QStringLiteral("window") : QStringLiteral("door");
        h.widthMm = oo.value(QStringLiteral("width_mm")).toDouble(900.0);
        h.heightMm = oo.value(QStringLiteral("height_mm")).toDouble(0.0);
        h.sillMm = oo.value(QStringLiteral("sill_mm")).toDouble(-1.0);
        h.swing = oo.value(QStringLiteral("swing")).toString();
        const double t = oo.value(QStringLiteral("offset_mm")).toDouble() + h.widthMm * 0.5;
        const Pt d = host->dir();
        h.center = Pt{host->p1.x + d.x * t, host->p1.y + d.y * t};
        h.box = AiRectMm{h.center.x, h.center.y, h.center.x, h.center.y};
        const auto arc = markBoxes.constFind(normKey(srcHandle));
        if (arc != markBoxes.constEnd()) {
            // Дуга начинается у петель, поэтому проём лежит под её габаритом, а не вокруг её центра.
            h.box = *arc;
            h.center = Pt{(arc->minX + arc->maxX) * 0.5, (arc->minY + arc->maxY) * 0.5};
        }
        hints.append(h);
    }

    // Местное начало координат: на геодезических отметках (>10^6 мм) точность проекций иначе теряется.
    const Pt org = segs.isEmpty() ? axisWalls.first().p1 : segs.first().a;
    auto move = [](Pt &p, double dx, double dy) {
        p.x += dx;
        p.y += dy;
    };
    for (WallSegment &s : segs) {
        move(s.a, -org.x, -org.y);
        move(s.b, -org.x, -org.y);
    }
    for (DetectedWall &w : axisWalls) {
        move(w.p1, -org.x, -org.y);
        move(w.p2, -org.x, -org.y);
    }
    for (OpeningHint &h : hints) {
        move(h.center, -org.x, -org.y);
        h.box = AiRectMm{h.box.minX - org.x, h.box.minY - org.y, h.box.maxX - org.x, h.box.maxY - org.y};
    }
    QList<DetectedWall> walls = detectWalls(segs, axisWalls, hints, warnings);
    placeOpenings(walls, hints, warnings);
    for (DetectedWall &w : walls) {
        move(w.p1, org.x, org.y);
        move(w.p2, org.x, org.y);
    }
    return walls;
}

// ---------------------------------------------------------------------------
// S6-04: сборочный чертёж (mech_assembly_v1)
// ---------------------------------------------------------------------------

struct SpecRow
{
    QString pos;
    QString designation;
    QString name;
    QString material;
    QString note;
    QString section;
    double qty = 0.0;
    double massKg = 0.0;
};

struct PositionLeader
{
    QString pos;
    Pt target;
    bool hasTarget = false;
    QString source;
};

struct MechShape
{
    AiRectMm box;
    QList<Pt> ring; // пусто для окружности
    Pt center;
    double radius = 0.0;

    double area() const
    {
        if (radius > 0.0) return 3.14159265358979 * radius * radius;
        double s = 0.0;
        for (int i = 0; i < ring.size(); ++i) {
            const Pt &p = ring[i];
            const Pt &q = ring[(i + 1) % ring.size()];
            s += p.x * q.y - q.x * p.y;
        }
        return std::abs(s) * 0.5;
    }
    bool contains(const Pt &p) const
    {
        if (radius > 0.0) return std::hypot(p.x - center.x, p.y - center.y) <= radius + 0.01;
        bool in = false;
        for (int i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
            if ((ring[i].y > p.y) != (ring[j].y > p.y) &&
                p.x < (ring[j].x - ring[i].x) * (p.y - ring[i].y) / (ring[j].y - ring[i].y) + ring[i].x) in = !in;
        }
        return in;
    }
    double edgeDistance(const Pt &p) const
    {
        if (radius > 0.0) return std::abs(std::hypot(p.x - center.x, p.y - center.y) - radius);
        double best = std::numeric_limits<double>::max();
        for (int i = 0; i < ring.size(); ++i) {
            const Pt &a = ring[i];
            const Pt &b = ring[(i + 1) % ring.size()];
            const double l2 = (b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y);
            const double t = l2 > 0.0 ? qBound(0.0, ((p.x - a.x) * (b.x - a.x) + (p.y - a.y) * (b.y - a.y)) / l2, 1.0) : 0.0;
            best = std::min(best, std::hypot(p.x - a.x - t * (b.x - a.x), p.y - a.y - t * (b.y - a.y)));
        }
        return best;
    }
};

double cellNumber(QString s)
{
    static const QRegularExpression re(QStringLiteral("\\d+(?:[.,]\\d+)?"));
    const QRegularExpressionMatch m = re.match(s);
    return m.hasMatch() ? m.captured(0).replace(QLatin1Char(','), QLatin1Char('.')).toDouble() : 0.0;
}

/// Таблица с графами «Поз.», «Наименование», «Кол.». Спецификации оборудования по ГОСТ 21.110 сюда не входят.
bool parseMechSpec(const QJsonObject &table, QList<SpecRow> &out)
{
    const QJsonArray rows = table.value(QStringLiteral("rows")).toArray();
    int cPos = -1, cDes = -1, cName = -1, cQty = -1, cMat = -1, cMass = -1, cNote = -1, head = -1;
    for (int r = 0; r < std::min<int>(4, rows.size()) && head < 0; ++r) {
        const QJsonArray row = rows.at(r).toArray();
        cPos = cDes = cName = cQty = cMat = cMass = cNote = -1;
        for (int c = 0; c < row.size(); ++c) {
            const QString u = row.at(c).toString().simplified().toUpper();
            if (containsAny(u, {"ЗАВОД", "ТИП, МАРКА", "ЕД. ИЗМ", "КОД ОБОРУД"})) return false;
            if (cPos < 0 && (containsAny(u, {"ПОЗ"}) || u == QLatin1String("POS") || u == QLatin1String("POS.") || u == QLatin1String("ITEM"))) cPos = c;
            else if (cDes < 0 && containsAny(u, {"ОБОЗНАЧ", "DESIGNATION", "PART NO", "PART NUMBER"})) cDes = c;
            else if (cName < 0 && containsAny(u, {"НАИМЕН", "NAME", "DESCRIPTION"})) cName = c;
            else if (cQty < 0 && containsAny(u, {"КОЛ", "QTY", "QUANTITY"})) cQty = c;
            else if (cMat < 0 && containsAny(u, {"МАТЕРИАЛ", "MATERIAL"})) cMat = c;
            else if (cMass < 0 && containsAny(u, {"МАССА", "MASS", "WEIGHT"})) cMass = c;
            else if (cNote < 0 && containsAny(u, {"ПРИМЕЧ", "NOTE", "REMARK"})) cNote = c;
        }
        if (cPos >= 0 && cName >= 0 && cQty >= 0) head = r;
    }
    if (head < 0) return false;

    static const QRegularExpression rePos(QStringLiteral("^\\d{1,3}[а-яa-z]?$"), QRegularExpression::CaseInsensitiveOption);
    QString section;
    const int before = out.size();
    int lastPart = -1;
    for (int r = head + 1; r < rows.size(); ++r) {
        const QJsonArray row = rows.at(r).toArray();
        auto cell = [&](int c) { return c >= 0 ? row.at(c).toString().simplified() : QString(); };
        const QString pos = cell(cPos);
        const QString name = cell(cName);
        if (rePos.match(pos).hasMatch()) {
            SpecRow s;
            s.pos = pos;
            s.designation = cell(cDes);
            s.name = name;
            s.material = cell(cMat);
            s.note = cell(cNote);
            s.section = section;
            s.qty = cellNumber(cell(cQty));
            s.massKg = cellNumber(cell(cMass));
            out.append(s);
            lastPart = out.size() - 1;
        } else if (pos.isEmpty() && !name.isEmpty()) {
            const QString u = name.toUpper();
            if (containsAny(u, {"ДОКУМЕНТАЦИЯ", "СБОРОЧНЫЕ ЕДИНИЦЫ", "ДЕТАЛИ", "СТАНДАРТНЫЕ ИЗДЕЛИЯ", "ПРОЧИЕ ИЗДЕЛИЯ",
                                "МАТЕРИАЛЫ", "КОМПЛЕКТЫ", "ASSEMBLIES", "PARTS", "STANDARD PARTS"})) {
                section = name;
                lastPart = -1;
            } else if (lastPart >= 0 && cell(cQty).isEmpty()) {
                out[lastPart].name = (out[lastPart].name + QLatin1Char(' ') + name).simplified(); // перенос строки наименования
            }
        }
    }
    return out.size() > before;
}

QString mechKindFromName(const QString &name, const QString &section)
{
    struct Rule { const char *kind; std::initializer_list<const char *> tokens; };
    static const Rule rules[] = {
        {"bearing", {"ПОДШИПН", "BEARING"}},
        {"cover", {"КРЫШК", "COVER", "ЗАГЛУШ"}},
        {"flange", {"ФЛАНЕЦ", "ФЛАНЦ", "FLANGE"}},
        {"gear", {"ШЕСТЕРН", "ЗУБЧАТ", "GEAR", "ШКИВ", "ЗВЕЗДОЧ", "PULLEY"}},
        {"bushing", {"ВТУЛК", "ГИЛЬЗ", "BUSHING", "SLEEVE"}},
        {"ring", {"КОЛЬЦ", "ПРОКЛАДК", "УПЛОТН", "МАНЖЕТ", "САЛЬНИК", "RING", "GASKET", "SEAL"}},
        {"washer", {"ШАЙБ", "WASHER"}},
        {"nut", {"ГАЙК", "NUT "}},
        {"bolt", {"БОЛТ", "ВИНТ", "ШПИЛЬК", "BOLT", "SCREW", "STUD"}},
        {"pin", {"ШТИФТ", "ПАЛЕЦ", "PIN"}},
        {"key", {"ШПОНК"}},
        {"housing", {"КОРПУС", "КАРТЕР", "HOUSING", "CASING", "СТАНИН"}},
        {"plate", {"ПЛИТА", "ПЛАСТИН", "ОСНОВАНИ", "PLATE", "BASE"}},
        {"bracket", {"КРОНШТЕЙН", "BRACKET", "СТОЙКА"}},
        {"spring", {"ПРУЖИН", "SPRING"}},
    };
    const QString u = name.toUpper() + QLatin1Char(' ');
    for (const Rule &r : rules) {
        if (containsAny(u, r.tokens)) return QString::fromLatin1(r.kind);
    }
    static const QRegularExpression shaft(QStringLiteral("(^|[^А-ЯA-Z])(ВАЛ|ОСЬ|SHAFT|AXLE|ШПИНДЕЛЬ|SPINDLE)($|[^А-ЯA-Z])"));
    if (shaft.match(u).hasMatch()) return QStringLiteral("shaft");
    if (section.toUpper().contains(QStringLiteral("СТАНДАРТН"))) return QStringLiteral("fastener");
    if (section.toUpper().contains(QStringLiteral("СБОРОЧН"))) return QStringLiteral("subassembly");
    return QStringLiteral("part");
}

/// Номера позиций на полках и концы их линий-выносок.
QList<PositionLeader> findPositionLeaders(const QJsonObject &mech)
{
    struct Path { QList<Pt> pts; };
    QList<Path> paths;
    for (const QJsonValue &lv : mech.value(QStringLiteral("lines")).toArray()) {
        Path p;
        Pt a, b;
        if (jsonPoint(lv.toObject().value(QStringLiteral("p1")), a) && jsonPoint(lv.toObject().value(QStringLiteral("p2")), b)) {
            p.pts = {a, b};
            paths.append(p);
        }
    }
    for (const QJsonValue &pv : mech.value(QStringLiteral("polylines")).toArray()) {
        const QJsonObject po = pv.toObject();
        const QJsonArray verts = po.value(QStringLiteral("vertices")).toArray();
        if (po.value(QStringLiteral("closed")).toBool() || verts.size() < 2 || verts.size() > 4) continue;
        Path p;
        for (const QJsonValue &vv : verts) {
            Pt q;
            if (jsonPoint(vv, q)) p.pts.append(q);
        }
        if (p.pts.size() == verts.size()) paths.append(p);
    }
    auto dist = [](const Pt &a, const Pt &b) { return std::hypot(a.x - b.x, a.y - b.y); };

    static const QRegularExpression rePos(QStringLiteral("^\\d{1,3}[а-яa-z]?$"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reSplit(QStringLiteral("[\\s,;]+"));
    QList<PositionLeader> out;
    for (const QJsonValue &tv : mech.value(QStringLiteral("texts")).toArray()) {
        const QJsonObject to = tv.toObject();
        AiRectMm box;
        if (!jsonBox(to.value(QStringLiteral("bbox")), box)) continue;
        const QStringList marks = to.value(QStringLiteral("text")).toString().simplified().split(reSplit, Qt::SkipEmptyParts);
        if (marks.isEmpty() || marks.size() > 8) continue;
        if (!std::all_of(marks.begin(), marks.end(), [&](const QString &m) { return rePos.match(m).hasMatch(); })) continue;

        PositionLeader ld;
        ld.source = to.value(QStringLiteral("type")).toString();
        if (ld.source == QLatin1String("MLEADER")) {
            // Вершины мультивыноски модуль DWG не отдаёт: позиция подтверждена, точка указания неизвестна.
            for (const QString &m : marks) {
                ld.pos = m;
                out.append(ld);
            }
            continue;
        }
        const double h = std::max(box.maxY - box.minY, 0.5);
        int shelf = -1;
        int shelfSeg = -1;
        double shelfGap = std::numeric_limits<double>::max();
        for (int i = 0; i < paths.size(); ++i) {
            for (int k = 0; k + 1 < paths[i].pts.size(); ++k) {
                const Pt &a = paths[i].pts[k];
                const Pt &b = paths[i].pts[k + 1];
                if (std::abs(a.y - b.y) > 0.02 * std::abs(a.x - b.x) || std::abs(a.x - b.x) > 40.0 * h) continue;
                const double overlap = std::min(std::max(a.x, b.x), box.maxX) - std::max(std::min(a.x, b.x), box.minX);
                if (overlap < 0.5 * (box.maxX - box.minX)) continue;
                const double gap = box.minY - a.y;
                if (gap < -0.35 * h || gap > 1.2 * h || std::abs(gap) >= shelfGap) continue;
                shelf = i;
                shelfSeg = k;
                shelfGap = std::abs(gap);
            }
        }
        if (shelf < 0) continue;
        const QList<Pt> &sp = paths[shelf].pts;
        const double tol = std::max(0.05, 0.1 * h);
        if (sp.size() > 2) {
            ld.target = shelfSeg == 0 ? sp.last() : sp.first();
            ld.hasTarget = true;
        } else {
            // Полка отдельной линией: ведём по примыкающей линии-выноске до её свободного конца.
            for (int i = 0; i < paths.size() && !ld.hasTarget; ++i) {
                if (i == shelf) continue;
                const QList<Pt> &lp = paths[i].pts;
                for (const Pt &e : {sp.first(), sp.last()}) {
                    if (dist(e, lp.first()) <= tol) ld.target = lp.last();
                    else if (dist(e, lp.last()) <= tol) ld.target = lp.first();
                    else continue;
                    ld.hasTarget = true;
                    break;
                }
            }
        }
        if (!ld.hasTarget) continue;
        for (const QString &m : marks) {
            ld.pos = m;
            out.append(ld);
        }
    }
    return out;
}

QList<MechShape> collectMechShapes(const QJsonObject &mech)
{
    QList<MechShape> shapes;
    for (const QJsonValue &pv : mech.value(QStringLiteral("polylines")).toArray()) {
        const QJsonObject po = pv.toObject();
        const QJsonArray verts = po.value(QStringLiteral("vertices")).toArray();
        if (!po.value(QStringLiteral("closed")).toBool() || verts.size() < 3) continue;
        MechShape s;
        s.box = AiRectMm{1e300, 1e300, -1e300, -1e300};
        for (const QJsonValue &vv : verts) {
            Pt q;
            if (!jsonPoint(vv, q)) continue;
            s.ring.append(q);
            s.box = AiRectMm{std::min(s.box.minX, q.x), std::min(s.box.minY, q.y), std::max(s.box.maxX, q.x), std::max(s.box.maxY, q.y)};
        }
        if (s.ring.size() < 3 || s.area() <= 0.0) continue;
        s.center = Pt{(s.box.minX + s.box.maxX) * 0.5, (s.box.minY + s.box.maxY) * 0.5};
        shapes.append(s);
    }
    for (const QJsonValue &cv : mech.value(QStringLiteral("circles")).toArray()) {
        MechShape s;
        s.radius = cv.toObject().value(QStringLiteral("radius")).toDouble();
        if (s.radius <= 0.0 || !jsonPoint(cv.toObject().value(QStringLiteral("center")), s.center)) continue;
        s.box = AiRectMm{s.center.x - s.radius, s.center.y - s.radius, s.center.x + s.radius, s.center.y + s.radius};
        shapes.append(s);
    }
    return shapes;
}

struct MechModel
{
    QJsonArray nodes;
    QJsonArray constraints;
    QJsonObject domainData;
    QList<AiGridAxis> datumsX;
    QList<AiGridAxis> datumsY;
    int specParts = 0;
    int positioned = 0;
    QStringList warnings;
};

double round3(double v) { return std::round(v * 1000.0) / 1000.0; }

/// auto-режим: спецификация с позициями и не менее двух тех же позиций на полках выносок.
bool looksLikeMechAssembly(const QList<QJsonObject> &payloads)
{
    QSet<QString> specPos;
    QSet<QString> ledPos;
    for (const QJsonObject &p : payloads) {
        QList<SpecRow> rows;
        for (const QJsonValue &tv : p.value(QStringLiteral("tables")).toArray()) parseMechSpec(tv.toObject(), rows);
        for (const SpecRow &r : rows) specPos.insert(normKey(r.pos));
        for (const PositionLeader &l : findPositionLeaders(p.value(QStringLiteral("mech")).toObject())) ledPos.insert(normKey(l.pos));
    }
    return specPos.intersect(ledPos).size() >= 2;
}

MechModel buildMechModel(const QList<QJsonObject> &payloads)
{
    MechModel m;
    QList<SpecRow> spec;
    QList<PositionLeader> leaders;
    QList<MechShape> shapes;
    QJsonArray dims;
    QList<double> xs;
    QList<double> ys;
    for (const QJsonObject &p : payloads) {
        for (const QJsonValue &tv : p.value(QStringLiteral("tables")).toArray()) parseMechSpec(tv.toObject(), spec);
        const QJsonObject mech = p.value(QStringLiteral("mech")).toObject();
        leaders += findPositionLeaders(mech);
        shapes += collectMechShapes(mech);
        for (const QJsonValue &dv : mech.value(QStringLiteral("dimensions")).toArray()) {
            const QString text = dv.toObject().value(QStringLiteral("text")).toString().simplified();
            const double v = cellNumber(text);
            if (v <= 0.0 || dims.size() >= 200) continue;
            dims.append(QJsonObject{{QStringLiteral("text"), text},
                                    {QStringLiteral("value_mm"), v},
                                    {QStringLiteral("is_diameter"), text.contains(QChar(0x00D8)) || text.contains(QChar(0x2300)) ||
                                                                   text.contains(QLatin1String("%%c"), Qt::CaseInsensitive)}});
        }
        // Осевые линии валов и отверстий становятся базами X/Y.
        for (const QJsonValue &lv : mech.value(QStringLiteral("centerlines")).toArray()) {
            Pt a, b;
            if (!jsonPoint(lv.toObject().value(QStringLiteral("p1")), a) || !jsonPoint(lv.toObject().value(QStringLiteral("p2")), b)) continue;
            const double len = std::hypot(b.x - a.x, b.y - a.y);
            if (len < 1.0) continue;
            if (std::abs(a.x - b.x) <= 0.001 * len) xs.append((a.x + b.x) * 0.5);
            else if (std::abs(a.y - b.y) <= 0.001 * len) ys.append((a.y + b.y) * 0.5);
        }
    }
    auto toDatums = [](QList<double> v, const QString &prefix) {
        std::sort(v.begin(), v.end());
        QList<AiGridAxis> out;
        for (double c : v) {
            if (!out.isEmpty() && c - out.last().coordMm < 0.5) continue;
            out.append(AiGridAxis{prefix + QString::number(out.size() + 1), round3(c)});
        }
        return out;
    };
    m.datumsX = toDatums(xs, QStringLiteral("CX"));
    m.datumsY = toDatums(ys, QStringLiteral("CY"));
    auto datumAt = [](const QList<AiGridAxis> &axes, double c) {
        for (const AiGridAxis &a : axes) {
            if (std::abs(a.coordMm - c) <= 0.5) return a.id;
        }
        return QString();
    };

    // Повтор позиции (спецификация и её копия на втором листе) не создаёт вторую деталь.
    QHash<QString, int> byPos;
    QList<SpecRow> parts;
    for (const SpecRow &r : spec) {
        if (byPos.contains(normKey(r.pos))) continue;
        byPos.insert(normKey(r.pos), parts.size());
        parts.append(r);
    }
    m.specParts = parts.size();
    QStringList orphan;
    for (const PositionLeader &l : leaders) {
        if (byPos.contains(normKey(l.pos))) continue;
        byPos.insert(normKey(l.pos), parts.size());
        SpecRow r;
        r.pos = l.pos;
        r.name = QStringLiteral("Поз. %1").arg(l.pos);
        parts.append(r);
        orphan.append(l.pos);
    }
    if (!orphan.isEmpty()) {
        m.warnings.append(QStringLiteral("Позиции на чертеже отсутствуют в спецификации: %1.").arg(orphan.join(QStringLiteral(", "))));
    }

    QStringList unplaced;
    QHash<QString, QStringList> coaxial; // база -> круглые детали на ней
    AiRectMm overall{1e300, 1e300, -1e300, -1e300};
    QSet<int> partShapes;
    static const QRegularExpression reDia(QStringLiteral("(?:[Ø⌀Ф]|%%[cC])\\s*(\\d+(?:[.,]\\d+)?)"));
    for (int i = 0; i < parts.size(); ++i) {
        const SpecRow &r = parts[i];
        const QString id = QStringLiteral("PART_%1").arg(sanitizeToken(r.pos, QString::number(i + 1)));
        const QString kind = mechKindFromName(r.name, r.section);
        QJsonObject n{{QStringLiteral("id"), id},
                      {QStringLiteral("kind"), kind},
                      {QStringLiteral("name"), r.name.isEmpty() ? QStringLiteral("Поз. %1").arg(r.pos) : r.name},
                      {QStringLiteral("pos"), static_cast<int>(cellNumber(r.pos))},
                      {QStringLiteral("pos_mark"), r.pos},
                      {QStringLiteral("qty"), std::max(1.0, r.qty)}};
        if (!r.designation.isEmpty()) n.insert(QStringLiteral("designation"), r.designation);
        if (!r.material.isEmpty()) n.insert(QStringLiteral("material"), r.material);
        if (!r.section.isEmpty()) n.insert(QStringLiteral("section"), r.section);
        if (!r.note.isEmpty()) n.insert(QStringLiteral("note"), r.note);
        if (r.massKg > 0.0) n.insert(QStringLiteral("mass_kg"), r.massKg);
        const QRegularExpressionMatch dm = reDia.match(r.name);
        double diameter = dm.hasMatch() ? dm.captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble() : 0.0;

        QJsonArray points;
        const PositionLeader *lead = nullptr;
        for (const PositionLeader &l : leaders) {
            if (normKey(l.pos) != normKey(r.pos) || !l.hasTarget) continue;
            if (!lead) lead = &l;
            points.append(QJsonArray{round3(l.target.x), round3(l.target.y)});
        }
        if (lead) {
            ++m.positioned;
            n.insert(QStringLiteral("leader_points_mm"), points);
            int hit = -1;
            double hitArea = std::numeric_limits<double>::max();
            for (int s = 0; s < shapes.size(); ++s) {
                const double a = shapes[s].area();
                const double edgeTol = 0.02 * std::sqrt(a);
                if (a < hitArea && (shapes[s].contains(lead->target) || shapes[s].edgeDistance(lead->target) <= edgeTol)) {
                    hit = s;
                    hitArea = a;
                }
            }
            Pt c = lead->target;
            if (hit >= 0) {
                const MechShape &s = shapes[hit];
                partShapes.insert(hit);
                c = s.center;
                const double w = s.box.maxX - s.box.minX;
                const double h = s.box.maxY - s.box.minY;
                n.insert(QStringLiteral("dx_mm"), round3(w));
                n.insert(QStringLiteral("dy_mm"), round3(h));
                static const QSet<QString> elongated{QStringLiteral("shaft"), QStringLiteral("bolt"), QStringLiteral("pin")};
                if (s.radius > 0.0) {
                    if (diameter <= 0.0) diameter = s.radius * 2.0;
                } else if (elongated.contains(kind)) {
                    n.insert(QStringLiteral("length_mm"), round3(std::max(w, h)));
                    if (diameter <= 0.0) diameter = std::min(w, h); // боковой вид тела вращения
                }
                overall = AiRectMm{std::min(overall.minX, s.box.minX), std::min(overall.minY, s.box.minY),
                                   std::max(overall.maxX, s.box.maxX), std::max(overall.maxY, s.box.maxY)};
            }
            n.insert(QStringLiteral("x_mm"), round3(c.x));
            n.insert(QStringLiteral("y_mm"), round3(c.y));
            const QString dx = datumAt(m.datumsX, c.x);
            const QString dy = datumAt(m.datumsY, c.y);
            if (!dx.isEmpty()) n.insert(QStringLiteral("datum_x"), dx);
            if (!dy.isEmpty()) n.insert(QStringLiteral("datum_y"), dy);
            static const QSet<QString> round{QStringLiteral("shaft"), QStringLiteral("bearing"), QStringLiteral("bushing"),
                                             QStringLiteral("gear"), QStringLiteral("ring"), QStringLiteral("flange"),
                                             QStringLiteral("cover")};
            if (hit >= 0 && round.contains(kind) && !dy.isEmpty()) coaxial[dy].append(id);
        } else {
            unplaced.append(r.pos);
        }
        if (diameter > 0.0) n.insert(QStringLiteral("diameter_mm"), round3(diameter));
        m.nodes.append(n);
    }
    if (!unplaced.isEmpty()) {
        m.warnings.append(QStringLiteral("Для позиций %1 точка указания выноски не найдена: координаты не заданы.")
                              .arg(unplaced.join(QStringLiteral(", "))));
    }
    QStringList axes = coaxial.keys();
    axes.sort();
    for (const QString &ax : axes) {
        const QStringList ids = coaxial.value(ax);
        if (ids.size() < 2) continue;
        QJsonArray targets = QJsonArray::fromStringList(ids);
        targets.append(QStringLiteral("datum:%1").arg(ax));
        m.constraints.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("COAX_%1").arg(ax)},
                                         {QStringLiteral("kind"), QStringLiteral("coaxial")},
                                         {QStringLiteral("targets"), targets}});
    }

    QJsonArray holes;
    for (int s = 0; s < shapes.size() && holes.size() < 200; ++s) {
        if (shapes[s].radius <= 0.0 || partShapes.contains(s)) continue;
        const QString hx = datumAt(m.datumsX, shapes[s].center.x);
        const QString hy = datumAt(m.datumsY, shapes[s].center.y);
        if (hx.isEmpty() || hy.isEmpty()) continue; // без осевых окружность отверстием не считаем
        holes.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("HOLE_%1").arg(holes.size() + 1)},
                                 {QStringLiteral("x_mm"), round3(shapes[s].center.x)},
                                 {QStringLiteral("y_mm"), round3(shapes[s].center.y)},
                                 {QStringLiteral("diameter_mm"), round3(shapes[s].radius * 2.0)},
                                 {QStringLiteral("datum_x"), hx},
                                 {QStringLiteral("datum_y"), hy}});
    }
    m.domainData.insert(QStringLiteral("holes"), holes);
    m.domainData.insert(QStringLiteral("dimensions"), dims);
    if (overall.maxX > overall.minX) {
        m.domainData.insert(QStringLiteral("overall_mm"), QJsonArray{round3(overall.maxX - overall.minX), round3(overall.maxY - overall.minY)});
    }
    return m;
}

/// Дополняет ответ модуля DWG построчными данными, которых нет в extract_twin_from_dwg.
// Marks printed beside the openings: each text goes to the nearest opening of its kind that has no mark yet.
void assignMarksFromTexts(const QJsonObject &payload, QList<DetectedWall> &walls)
{
    struct Pair { double distance; int text; int wall; int opening; };
    const QJsonArray texts = payload.value(QStringLiteral("mark_texts")).toArray();
    QList<Pair> pairs;
    for (int t = 0; t < texts.size(); ++t) {
        const QJsonObject o = texts.at(t).toObject();
        const QChar first = o.value(QStringLiteral("text")).toString().trimmed().toUpper().at(0);
        const bool window = QStringLiteral("ОOВW").contains(first), door = QStringLiteral("ДD").contains(first);
        const double x = o.value(QStringLiteral("x")).toDouble(), y = o.value(QStringLiteral("y")).toDouble();
        for (int w = 0; w < walls.size(); ++w) {
            const DetectedWall &wall = walls.at(w);
            const double len = std::max(1.0, wall.lengthMm());
            for (int k = 0; k < wall.openings.size(); ++k) {
                const DetectedOpening &op = wall.openings.at(k);
                const bool isWindow = op.kind == QLatin1String("window");
                if (!op.mark.isEmpty() || (window && !isWindow) || (door && isWindow)) continue;
                const double mid = (op.at.a + op.at.len() / 2.0) / len;
                const double d = std::hypot(wall.p1.x + (wall.p2.x - wall.p1.x) * mid - x, wall.p1.y + (wall.p2.y - wall.p1.y) * mid - y);
                if (d <= wall.thicknessMm / 2.0 + std::max(900.0, op.at.len() / 2.0)) pairs.append(Pair{d, t, w, k});
            }
        }
    }
    std::stable_sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.distance < b.distance; });
    QSet<int> used;
    for (const Pair &p : pairs) {
        QString &mark = walls[p.wall].openings[p.opening].mark;
        if (used.contains(p.text) || !mark.isEmpty()) continue;
        mark = texts.at(p.text).toObject().value(QStringLiteral("text")).toString();
        used.insert(p.text);
    }
}

void enrichPayload(const QString &path, const QString &domain, QJsonObject &payload)
{
    QJsonArray warnings = payload.value(QStringLiteral("warnings")).toArray();
    auto spatial = [&](const QJsonArray &types, const QJsonArray &layers, bool expand, const QString &block = QString()) {
        QJsonObject args{{QStringLiteral("file_path"), path},
                         {QStringLiteral("types"), types},
                         {QStringLiteral("expand_blocks"), expand},
                         {QStringLiteral("max_results"), 1000}};
        if (!layers.isEmpty()) args.insert(QStringLiteral("layers"), layers);
        if (!block.isEmpty()) args.insert(QStringLiteral("block_name"), block);
        const QJsonObject resp = AiDwgEngine::queryDwgSpatial(args);
        const QJsonObject r = resp.value(QStringLiteral("result")).toObject();
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            warnings.append(QStringLiteral("уточнение геометрии не выполнено: %1").arg(resp.value(QStringLiteral("error")).toString()));
        } else if (r.value(QStringLiteral("matched_count")).toInt() > r.value(QStringLiteral("returned_count")).toInt()) {
            warnings.append(QStringLiteral("учтены первые %1 из %2 объектов %3.")
                                .arg(r.value(QStringLiteral("returned_count")).toInt())
                                .arg(r.value(QStringLiteral("matched_count")).toInt())
                                .arg(types.first().toString()));
        }
        return r.value(QStringLiteral("items")).toArray();
    };
    auto rows = [&](const QJsonArray &types, const QJsonArray &fields) {
        const QJsonObject resp = AiDwgEngine::extractDwgData(QJsonObject{
            {QStringLiteral("file_path"), path}, {QStringLiteral("entity_types"), types},
            {QStringLiteral("fields"), fields}, {QStringLiteral("max_rows"), 20000}});
        const QJsonObject r = resp.value(QStringLiteral("result")).toObject();
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            warnings.append(QStringLiteral("построчные данные не получены: %1").arg(resp.value(QStringLiteral("error")).toString()));
        }
        return r.value(QStringLiteral("rows")).toArray();
    };

    const QJsonArray wallsRaw = payload.value(QStringLiteral("walls_raw")).toArray();
    if (!wallsRaw.isEmpty()) {
        bool closed = false;
        for (const QJsonValue &wv : wallsRaw) {
            if (wv.toObject().contains(QStringLiteral("thickness_mm"))) closed = true;
        }
        if (closed) {
            payload.insert(QStringLiteral("wall_polylines"),
                           spatial({QStringLiteral("LWPOLYLINE")},
                                   {QStringLiteral("СТЕН"), QStringLiteral("ПЕРЕГОРОД"), QStringLiteral("WALL"), QStringLiteral("PARTIT")}, false));
        }
        const QJsonArray inserts = rows({QStringLiteral("insert")},
            {QStringLiteral("handle"), QStringLiteral("layer"), QStringLiteral("layout"), QStringLiteral("block_name"),
             QStringLiteral("min_x"), QStringLiteral("min_y"), QStringLiteral("max_x"), QStringLiteral("max_y"),
             QStringLiteral("center_x"), QStringLiteral("center_y"), QStringLiteral("attributes")});
        if (!inserts.isEmpty()) payload.insert(QStringLiteral("insert_rows"), inserts);
        QSet<QString> openingBlocks;
        for (const QJsonValue &rv : inserts) {
            const QJsonObject row = rv.toObject();
            const QString name = row.value(QStringLiteral("block_name")).toString();
            const bool opening = !openingKindFromName(name).isEmpty() ||
                                 !openingKindFromName(row.value(QStringLiteral("layer")).toString()).isEmpty();
            if (opening && !name.isEmpty() && openingBlocks.size() < 40) openingBlocks.insert(name);
        }
        QJsonArray blockGeometry;
        for (const QString &name : openingBlocks) {
            for (const QJsonValue &gv : spatial({QStringLiteral("LINE"), QStringLiteral("ARC"), QStringLiteral("LWPOLYLINE"),
                                                 QStringLiteral("POLYLINE2D"), QStringLiteral("CIRCLE"), QStringLiteral("ELLIPSE"),
                                                 QStringLiteral("SPLINE"), QStringLiteral("HATCH"), QStringLiteral("SOLID")}, {}, true, name)) {
                blockGeometry.append(gv);
            }
        }
        if (!blockGeometry.isEmpty()) payload.insert(QStringLiteral("opening_block_geometry"), blockGeometry);
        payload.insert(QStringLiteral("opening_marks"),
                       spatial({QStringLiteral("LINE"), QStringLiteral("ARC"), QStringLiteral("LWPOLYLINE")},
                               {QStringLiteral("ДВЕР"), QStringLiteral("DOOR"), QStringLiteral("ОКН"), QStringLiteral("WINDOW"), QStringLiteral("GLAZ")}, false));
    }

    bool wantMech = domain == QLatin1String("mech_assembly_v1");
    if (!wantMech && domain.isEmpty() && wallsRaw.isEmpty()) {
        QList<SpecRow> spec;
        for (const QJsonValue &tv : payload.value(QStringLiteral("tables")).toArray()) parseMechSpec(tv.toObject(), spec);
        wantMech = !spec.isEmpty();
    }
    if (wantMech) {
        QJsonObject mech;
        mech.insert(QStringLiteral("texts"), spatial({QStringLiteral("MTEXT"), QStringLiteral("TEXT"), QStringLiteral("MLEADER")}, {}, false));
        mech.insert(QStringLiteral("dimensions"), spatial({QStringLiteral("DIMENSION")}, {}, false));
        mech.insert(QStringLiteral("polylines"), spatial({QStringLiteral("LWPOLYLINE")}, {}, true));
        mech.insert(QStringLiteral("circles"), spatial({QStringLiteral("CIRCLE")}, {}, true));
        const QJsonArray lines = spatial({QStringLiteral("LINE")}, {}, true);
        QSet<QString> center;
        for (const QJsonValue &rv : rows({QStringLiteral("line")}, {QStringLiteral("handle"), QStringLiteral("linetype")})) {
            const QString lt = rv.toObject().value(QStringLiteral("linetype")).toString().toUpper();
            if (containsAny(lt, {"CENTER", "ОСЕВ", "DASHDOT", "ШТРИХПУНКТ", "ACAD_ISO04", "ACAD_ISO10"})) {
                center.insert(rv.toObject().value(QStringLiteral("handle")).toString());
            }
        }
        QJsonArray plain;
        QJsonArray axes;
        for (const QJsonValue &lv : lines) {
            const QJsonObject lo = lv.toObject();
            const QString layer = lo.value(QStringLiteral("layer")).toString().toUpper();
            const bool isAxis = center.contains(lo.value(QStringLiteral("handle")).toString()) ||
                                containsAny(layer, {"ОСИ", "ОСЬ", "ОСЕВ", "AXIS", "AXES", "CENTER"});
            (isAxis ? axes : plain).append(lo);
        }
        mech.insert(QStringLiteral("lines"), plain);
        mech.insert(QStringLiteral("centerlines"), axes);
        payload.insert(QStringLiteral("mech"), mech);
    }
    payload.insert(QStringLiteral("warnings"), warnings);
}

} // namespace

QJsonObject AiTwinDwgExtractionResult::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error"), error},
        {QStringLiteral("twin_json"), twinJson},
        {QStringLiteral("source_summaries"), sourceSummaries},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("assumptions"), QJsonArray::fromStringList(assumptions)},
        {QStringLiteral("stats"), QJsonObject{
            {QStringLiteral("sources_count"), sourceSummaries.size()},
            {QStringLiteral("grid_x_count"), ir.grid.x.size()},
            {QStringLiteral("grid_y_count"), ir.grid.y.size()},
            {QStringLiteral("levels_count"), ir.levels.size()},
            {QStringLiteral("rooms_count"), ir.rooms.size()},
            {QStringLiteral("walls_count"), ir.walls.size()},
            {QStringLiteral("openings_count"), ir.openings.size()},
            {QStringLiteral("nodes_count"), ir.nodes.size()},
            {QStringLiteral("artifacts_count"), ir.artifacts.size()}
        }}
    };
    if (!writtenPath.isEmpty()) {
        obj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(writtenPath));
    }
    return obj;
}

AiTwinDwgExtractionResult AiTwinDwgExtractor::extractFromFiles(
    const QStringList &dwgPaths,
    const AiTwinDwgExtractionOptions &opts)
{
    AiTwinDwgExtractionResult res;
    if (dwgPaths.isEmpty()) {
        res.error = QStringLiteral("Не указаны пути к файлам DWG для извлечения (extract_twin_from_dwg).");
        return res;
    }

    QStringList cleanPaths;
    cleanPaths.reserve(dwgPaths.size());
    for (const QString &raw : dwgPaths) {
        const QString p = raw.trimmed();
        if (p.isEmpty()) {
            res.error = QStringLiteral("Передан пустой путь DWG в extract_twin_from_dwg.");
            return res;
        }
        const QFileInfo fi(p);
        if (!fi.exists() || !fi.isFile()) {
            res.error = QStringLiteral("Файл DWG не найден: %1").arg(QDir::toNativeSeparators(p));
            return res;
        }
        cleanPaths.append(fi.absoluteFilePath());
    }

    const QString domain = opts.domain.trimmed().toLower();
    if (!domain.isEmpty() && domain != QLatin1String("aec_building_v1") && domain != QLatin1String("mech_assembly_v1")) {
        res.error = QStringLiteral("Неизвестный domain '%1' для извлечения DWG (ожидается aec_building_v1 или mech_assembly_v1).").arg(opts.domain);
        return res;
    }

    QList<QJsonObject> payloads;
    payloads.reserve(cleanPaths.size());
    for (const QString &p : cleanPaths) {
        // A drawing in other units is scaled by the engine once; the further queries read the scaled copy.
        QTemporaryDir scaledDir;
        const QString scaledCopy = scaledDir.isValid() ? scaledDir.filePath(QStringLiteral("scaled.dwg")) : QString();
        const QJsonObject rawResp = AiDwgEngine::extractTwinFromDwg(p, QJsonObject{
            {QStringLiteral("units"), opts.units.trimmed().toLower()}, {QStringLiteral("scaled_copy_path"), scaledCopy}});
        if (!rawResp.value(QStringLiteral("ok")).toBool(false)) {
            res.error = rawResp.value(QStringLiteral("error")).toString(
                QStringLiteral("Ошибка извлечения данных из DWG: %1").arg(QDir::toNativeSeparators(p)));
            return res;
        }
        QJsonObject payload = rawResp.value(QStringLiteral("result")).toObject();
        const QJsonObject units = payload.value(QStringLiteral("units")).toObject();
        const bool scaled = std::abs(units.value(QStringLiteral("mm_per_unit")).toDouble(1.0) - 1.0) > 1e-9;
        if (!scaled) enrichPayload(p, domain, payload);
        else if (units.value(QStringLiteral("scaled_copy")).toBool()) enrichPayload(scaledCopy, domain, payload);
        payloads.append(payload);
    }

    return mergeExtractedPayloads(payloads, cleanPaths, opts);
}

AiTwinDwgExtractionResult AiTwinDwgExtractor::mergeExtractedPayloads(
    const QList<QJsonObject> &extractedPayloads,
    const QStringList &sourcePaths,
    const AiTwinDwgExtractionOptions &opts)
{
    AiTwinDwgExtractionResult res;
    if (extractedPayloads.isEmpty()) {
        res.error = QStringLiteral("Список извлечённых DWG-данных пуст.");
        return res;
    }
    if (!sourcePaths.isEmpty() && sourcePaths.size() != extractedPayloads.size()) {
        res.error = QStringLiteral("Несоответствие количества путей (%1) и извлечённых DWG-структур (%2).")
                        .arg(sourcePaths.size()).arg(extractedPayloads.size());
        return res;
    }

    AiBuildingIr ir;
    ir.schemaVersion = AiBuildingIr::kSupportedSchemaVersion;
    ir.usesTwoLayerLayout = true;
    ir.project.units = QStringLiteral("mm");
    ir.project.standardsProfile = QStringLiteral("RU_GOST");

    QString foundCode = opts.projectCode.trimmed();
    QString foundName = opts.projectName.trimmed();
    QString foundStage = opts.stage.trimmed();

    QList<DatumItem> rawX;
    QList<DatumItem> rawY;
    QHash<QString, QList<QPair<double, QString>>> xLabelCoords;
    QHash<QString, QList<QPair<double, QString>>> yLabelCoords;

    QSet<QString> globalUsedIds;
    QHash<QString, AiBuildingLevel> levelMap;
    QStringList levelOrder;

    QSet<QString> seenRoomKeys;
    int totalRoomsExtracted = 0;
    int totalContoursExtracted = 0;
    int totalTablesExtracted = 0;
    int totalBlockGroups = 0;
    QStringList roomLabels;

    // Стены и проёмы каждого листа. Сборочный чертёж определяется, только если стен нет ни на одном листе.
    const QString wantedDomain = opts.domain.trimmed().toLower();
    QList<QList<DetectedWall>> sheetWalls;
    QStringList sheetLevelIds;
    bool anyWalls = false;
    for (int idx = 0; idx < extractedPayloads.size(); ++idx) {
        QStringList notes;
        sheetWalls.append(wantedDomain == QLatin1String("mech_assembly_v1") ? QList<DetectedWall>()
                                                                          : wallsFromPayload(extractedPayloads.at(idx), notes));
        anyWalls = anyWalls || !sheetWalls.last().isEmpty();
        const QString src = idx < sourcePaths.size() ? QFileInfo(sourcePaths.at(idx)).fileName() : QStringLiteral("DWG");
        for (const QString &n : notes) res.warnings.append(src + QStringLiteral(": ") + n);
    }
    const bool mechDomain = wantedDomain == QLatin1String("mech_assembly_v1") ||
                            (wantedDomain.isEmpty() && !anyWalls && looksLikeMechAssembly(extractedPayloads));

    for (int idx = 0; idx < sheetWalls.size(); ++idx) assignMarksFromTexts(extractedPayloads.at(idx), sheetWalls[idx]);

    const QString baseRoot = resolveRelativeProjectRoot(opts);
    const QString fallbackLevel = opts.levelId.trimmed().isEmpty() ? QStringLiteral("L1") : opts.levelId.trimmed();

    for (int idx = 0; idx < extractedPayloads.size(); ++idx) {
        const QJsonObject payload = extractedPayloads.at(idx);
        QString srcPath = idx < sourcePaths.size() ? sourcePaths.at(idx) : payload.value(QStringLiteral("file_path")).toString();
        if (srcPath.trimmed().isEmpty()) {
            srcPath = QStringLiteral("sheet_%1.dwg").arg(idx + 1);
        }
        const QString srcName = QFileInfo(srcPath).fileName();

        const QJsonObject meta = payload.value(QStringLiteral("project_meta")).toObject();
        if (foundCode.isEmpty()) foundCode = meta.value(QStringLiteral("code")).toString().trimmed();
        if (foundName.isEmpty()) {
            foundName = meta.value(QStringLiteral("name")).toString().trimmed();
            if (foundName.isEmpty()) foundName = meta.value(QStringLiteral("title")).toString().trimmed();
        }
        if (foundStage.isEmpty()) foundStage = meta.value(QStringLiteral("stage")).toString().trimmed();

        const QString sheetLevel = (opts.levelId.trimmed().isEmpty() || extractedPayloads.size() > 1)
            ? inferLevelFromFilename(srcPath, fallbackLevel)
            : fallbackLevel;
        if (!levelMap.contains(normKey(sheetLevel))) {
            AiBuildingLevel lvl;
            lvl.id = sheetLevel;
            const int rank = levelRankFromId(sheetLevel);
            lvl.name = QStringLiteral("Этаж %1").arg(rank);
            lvl.elevationMm = (rank - 1) * 3300.0;
            levelMap.insert(normKey(sheetLevel), lvl);
            levelOrder.append(sheetLevel);
        }
        sheetLevelIds.append(sheetLevel);

        const QJsonObject datums = payload.value(QStringLiteral("datums")).toObject();
        const QJsonArray dxArr = datums.value(QStringLiteral("x")).toArray();
        for (const QJsonValue &xv : dxArr) {
            const QJsonObject xo = xv.toObject();
            const QString id = xo.value(QStringLiteral("id")).toString().trimmed();
            const double coord = xo.value(QStringLiteral("coord_mm")).toDouble(std::numeric_limits<double>::quiet_NaN());
            if (id.isEmpty() || !std::isfinite(coord)) continue;
            rawX.append(DatumItem{id, coord, srcName});
            xLabelCoords[normKey(id)].append(qMakePair(coord, srcName));
        }

        const QJsonArray dyArr = datums.value(QStringLiteral("y")).toArray();
        for (const QJsonValue &yv : dyArr) {
            const QJsonObject yo = yv.toObject();
            const QString id = yo.value(QStringLiteral("id")).toString().trimmed();
            const double coord = yo.value(QStringLiteral("coord_mm")).toDouble(std::numeric_limits<double>::quiet_NaN());
            if (id.isEmpty() || !std::isfinite(coord)) continue;
            rawY.append(DatumItem{id, coord, srcName});
            yLabelCoords[normKey(id)].append(qMakePair(coord, srcName));
        }

        QJsonArray roomsArr = payload.value(QStringLiteral("rooms")).toArray();
        enrichRoomsFromTables(payload, roomsArr);
        for (int ri = 0; ri < roomsArr.size(); ++ri) {
            const QJsonObject ro = roomsArr.at(ri).toObject();
            QString rNum = ro.value(QStringLiteral("number")).toString().trimmed();
            QString rName = ro.value(QStringLiteral("name")).toString().trimmed();
            if (rNum.isEmpty() && rName.isEmpty()) continue;

            const QString dedupKey = normKey(sheetLevel) + QLatin1Char('|') + normKey(rNum.isEmpty() ? rName : rNum);
            if (seenRoomKeys.contains(dedupKey)) {
                continue;
            }
            seenRoomKeys.insert(dedupKey);

            AiBuildingRoom room;
            QString baseRoomId = QStringLiteral("R_%1_%2")
                .arg(sanitizeToken(sheetLevel, QStringLiteral("L1")),
                     sanitizeToken(rNum.isEmpty() ? QString::number(totalRoomsExtracted + 1) : rNum, QStringLiteral("1")));
            QString candId = baseRoomId;
            int suffix = 2;
            while (globalUsedIds.contains(normKey(candId))) {
                candId = QStringLiteral("%1_%2").arg(baseRoomId).arg(suffix++);
            }
            globalUsedIds.insert(normKey(candId));

            room.id = candId;
            room.number = rNum.isEmpty() ? QString::number(totalRoomsExtracted + 1) : rNum;
            room.name = rName.isEmpty() ? QStringLiteral("Помещение %1").arg(room.number) : rName;
            room.level = sheetLevel;

            const QJsonArray bArr = ro.value(QStringLiteral("bounds_mm")).toArray();
            if (ro.value(QStringLiteral("has_bounds_mm")).toBool(false) && bArr.size() == 4) {
                const double x0 = bArr.at(0).toDouble();
                const double y0 = bArr.at(1).toDouble();
                const double x1 = bArr.at(2).toDouble();
                const double y1 = bArr.at(3).toDouble();
                if (std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1) &&
                    x1 > x0 + 1.0 && y1 > y0 + 1.0) {
                    room.hasBoundsMm = true;
                    room.boundsMm = AiRectMm{x0, y0, x1, y1};
                }
            }
            if (ro.value(QStringLiteral("polygon_mm")).isArray()) {
                for (const QJsonValue &pv : ro.value(QStringLiteral("polygon_mm")).toArray()) {
                    const QJsonArray xy = pv.toArray();
                    if (xy.size() >= 2) {
                        room.polygonMm.append(AiPoint2dMm{xy.at(0).toDouble(), xy.at(1).toDouble()});
                    }
                }
            }
            double area = ro.value(QStringLiteral("area_m2")).toDouble(0.0);
            if (area <= 0.0 && !room.hasBoundsMm && !room.hasPolygonMm()) {
                // A name without a contour and an area is not a room yet: kept as a label, the area is not made up.
                ir.nodes.append(QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("N_%1").arg(room.id)},
                    {QStringLiteral("kind"), QStringLiteral("room_label")},
                    {QStringLiteral("level"), sheetLevel},
                    {QStringLiteral("source"), srcName},
                    {QStringLiteral("number"), rNum},
                    {QStringLiteral("name"), rName},
                    {QStringLiteral("center_mm"), ro.value(QStringLiteral("center_mm")).toArray()}
                });
                roomLabels << (rNum + QLatin1Char(' ') + rName).trimmed();
                continue;
            }
            if (area > 0.0 && (room.hasBoundsMm || room.hasPolygonMm())) {
                const double calcArea = room.hasPolygonMm() ? room.polygonAreaM2() : room.boundsMm.areaM2();
                const double relDiff = std::abs(area - calcArea) / std::max(calcArea, 1e-9);
                if (relDiff > 0.45) {
                    res.warnings.append(
                        QStringLiteral("%1: площадь контура помещения '%2' (%3 м²) расходится с маркой (%4 м²); привязка границ снята.")
                            .arg(srcName, room.number).arg(calcArea, 0, 'f', 2).arg(area, 0, 'f', 2));
                    room.hasBoundsMm = false;
                    room.boundsMm = AiRectMm{};
                    room.polygonMm.clear();
                }
            } else if (area <= 0.0 && (room.hasBoundsMm || room.hasPolygonMm())) {
                area = room.hasPolygonMm() ? room.polygonAreaM2() : room.boundsMm.areaM2();
            }
            room.areaM2 = std::round(area * 100.0) / 100.0;
            ir.rooms.append(room);
            totalRoomsExtracted++;
        }

        // Universal Layer 1 nodes from extracted block insert groups and tables
        const QJsonObject blkObj = payload.value(QStringLiteral("block_inserts")).toObject();
        const QJsonArray blkItems = mechDomain ? QJsonArray() : blkObj.value(QStringLiteral("items")).toArray();
        for (int bi = 0; bi < blkItems.size() && ir.nodes.size() < 200; ++bi) {
            const QJsonObject b = blkItems.at(bi).toObject();
            const QString bName = b.value(QStringLiteral("name")).toString().trimmed();
            if (bName.isEmpty()) continue;
            QString nid = QStringLiteral("N_BLK_%1_%2").arg(idx + 1).arg(sanitizeToken(bName, QStringLiteral("BLK")));
            int suf = 2;
            const QString baseNid = nid;
            while (globalUsedIds.contains(normKey(nid))) {
                nid = QStringLiteral("%1_%2").arg(baseNid).arg(suf++);
            }
            globalUsedIds.insert(normKey(nid));
            ir.nodes.append(QJsonObject{
                {QStringLiteral("id"), nid},
                {QStringLiteral("kind"), QStringLiteral("block_group")},
                {QStringLiteral("level"), sheetLevel},
                {QStringLiteral("source"), srcName},
                {QStringLiteral("block_name"), bName},
                {QStringLiteral("layer"), b.value(QStringLiteral("layer")).toString()},
                {QStringLiteral("count"), b.value(QStringLiteral("count")).toInt(1)},
                {QStringLiteral("sample_positions_mm"), b.value(QStringLiteral("sample_positions_mm")).toArray()}
            });
            totalBlockGroups++;
        }

        const QJsonArray tbls = payload.value(QStringLiteral("tables")).toArray();
        totalTablesExtracted += tbls.size();
        for (int ti = 0; !mechDomain && ti < tbls.size() && ir.nodes.size() < 240; ++ti) {
            const QJsonObject to = tbls.at(ti).toObject();
            QString nid = QStringLiteral("N_TBL_%1_%2").arg(idx + 1).arg(ti + 1);
            int suf = 2;
            const QString baseNid = nid;
            while (globalUsedIds.contains(normKey(nid))) {
                nid = QStringLiteral("%1_%2").arg(baseNid).arg(suf++);
            }
            globalUsedIds.insert(normKey(nid));
            ir.nodes.append(QJsonObject{
                {QStringLiteral("id"), nid},
                {QStringLiteral("kind"), QStringLiteral("table")},
                {QStringLiteral("level"), sheetLevel},
                {QStringLiteral("source"), srcName},
                {QStringLiteral("title"), to.value(QStringLiteral("title")).toString()},
                {QStringLiteral("row_count"), to.value(QStringLiteral("row_count")).toInt(0)},
                {QStringLiteral("col_count"), to.value(QStringLiteral("col_count")).toInt(0)}
            });
        }

        const QJsonArray contours = payload.value(QStringLiteral("closed_contours")).toArray();
        totalContoursExtracted += contours.size();

        res.sourceSummaries.append(QJsonObject{
            {QStringLiteral("file"), srcName},
            {QStringLiteral("level"), sheetLevel},
            {QStringLiteral("file_sha256"), payload.value(QStringLiteral("file_sha256")).toString()},
            {QStringLiteral("datums_x"), dxArr.size()},
            {QStringLiteral("datums_y"), dyArr.size()},
            {QStringLiteral("rooms"), roomsArr.size()},
            {QStringLiteral("closed_contours"), contours.size()},
            {QStringLiteral("block_inserts"), blkObj.value(QStringLiteral("total_count")).toInt(0)},
            {QStringLiteral("tables"), tbls.size()}
        });

        for (const QJsonValue &wv : payload.value(QStringLiteral("warnings")).toArray()) {
            const QString w = wv.toString().trimmed();
            if (!w.isEmpty()) res.warnings.append(srcName + QStringLiteral(": ") + w);
        }
    }

    if (!roomLabels.isEmpty()) {
        res.warnings.append(QStringLiteral("Помещения без площади и контура не внесены в список помещений, их подписи сохранены узлами room_label: %1%2.")
                                .arg(roomLabels.mid(0, 20).join(QStringLiteral(", ")),
                                     roomLabels.size() > 20 ? QStringLiteral(" и ещё %1").arg(roomLabels.size() - 20) : QString()));
    }

    // Cross-sheet axis coordinate drift warnings
    auto checkAxisDrift = [&](const QString &dirLabel, const QHash<QString, QList<QPair<double, QString>>> &labelMap) {
        for (auto it = labelMap.constBegin(); it != labelMap.constEnd(); ++it) {
            const auto &entries = it.value();
            if (entries.size() < 2) continue;
            double minC = entries.first().first;
            double maxC = entries.first().first;
            for (const auto &p : entries) {
                if (p.first < minC) minC = p.first;
                if (p.first > maxC) maxC = p.first;
            }
            if (maxC - minC > std::max(25.0, opts.datumDedupeMm)) {
                res.warnings.append(
                    QStringLiteral("Межлистовое расхождение оси %1:'%2' (%3..%4 мм).")
                        .arg(dirLabel, it.key())
                        .arg(std::round(minC))
                        .arg(std::round(maxC)));
            }
        }
    };
    checkAxisDrift(QStringLiteral("X"), xLabelCoords);
    checkAxisDrift(QStringLiteral("Y"), yLabelCoords);

    // Sort & dedupe merged datums monotonically without global ID collisions
    auto mergeDatumList = [&](QList<DatumItem> items, const QString &dirTag) -> QList<AiGridAxis> {
        std::sort(items.begin(), items.end(), [](const DatumItem &a, const DatumItem &b) {
            if (std::abs(a.coordMm - b.coordMm) > 1e-6) return a.coordMm < b.coordMm;
            return a.id < b.id;
        });
        QList<AiGridAxis> outAxes;
        const double dedupeTol = std::max(1.0, opts.datumDedupeMm);
        for (const DatumItem &it : items) {
            if (!outAxes.isEmpty() && std::abs(it.coordMm - outAxes.last().coordMm) <= dedupeTol) {
                continue;
            }
            QString cleanId = it.id.trimmed();
            if (cleanId.isEmpty() || globalUsedIds.contains(normKey(cleanId))) {
                const QString base = cleanId.isEmpty() ? dirTag : cleanId;
                int s = 2;
                QString alt = QStringLiteral("%1_%2").arg(base).arg(s++);
                while (globalUsedIds.contains(normKey(alt))) {
                    alt = QStringLiteral("%1_%2").arg(base).arg(s++);
                }
                cleanId = alt;
            }
            globalUsedIds.insert(normKey(cleanId));
            outAxes.append(AiGridAxis{cleanId, std::round(it.coordMm * 1000.0) / 1000.0});
        }
        return outAxes;
    };
    ir.grid.x = mergeDatumList(rawX, QStringLiteral("X"));
    ir.grid.y = mergeDatumList(rawY, QStringLiteral("Y"));

    const bool axesFound = !ir.grid.x.isEmpty() || !ir.grid.y.isEmpty();

    // План без сетки осей: крайние оси стен служат базами, иначе стены не к чему привязать.
    if (anyWalls && (ir.grid.x.isEmpty() || ir.grid.y.isEmpty())) {
        AiRectMm ext{1e300, 1e300, -1e300, -1e300};
        for (const QList<DetectedWall> &sheet : sheetWalls) {
            for (const DetectedWall &w : sheet) {
                ext = AiRectMm{std::min({ext.minX, w.p1.x, w.p2.x}), std::min({ext.minY, w.p1.y, w.p2.y}),
                               std::max({ext.maxX, w.p1.x, w.p2.x}), std::max({ext.maxY, w.p1.y, w.p2.y})};
            }
        }
        auto synth = [&](const QString &tag, double lo, double hi, const QString &srcName) {
            QList<DatumItem> items{DatumItem{tag + QStringLiteral("1"), lo, srcName}};
            if (hi - lo > std::max(1.0, opts.datumDedupeMm)) items.append(DatumItem{tag + QStringLiteral("2"), hi, srcName});
            return mergeDatumList(items, tag);
        };
        const QString src = QStringLiteral("walls");
        if (ir.grid.x.isEmpty()) ir.grid.x = synth(QStringLiteral("WX"), ext.minX, ext.maxX, src);
        if (ir.grid.y.isEmpty()) ir.grid.y = synth(QStringLiteral("WY"), ext.minY, ext.maxY, src);
        res.warnings.append(QStringLiteral("Координационные оси на чертеже не найдены: базами приняты крайние оси стен (WX, WY)."));
    }

    // Finalize levels sorted ascending by elevation, avoiding ID clash with axes
    for (const QString &lid : levelOrder) {
        AiBuildingLevel lvl = levelMap.value(normKey(lid));
        if (globalUsedIds.contains(normKey(lvl.id))) {
            QString alt = QStringLiteral("LVL_%1").arg(lvl.id);
            int s = 2;
            while (globalUsedIds.contains(normKey(alt))) {
                alt = QStringLiteral("LVL_%1_%2").arg(lvl.id).arg(s++);
            }
            const QString oldId = lvl.id;
            lvl.id = alt;
            for (AiBuildingRoom &r : ir.rooms) {
                if (r.level == oldId) r.level = alt;
            }
            for (QString &sid : sheetLevelIds) {
                if (sid == oldId) sid = alt;
            }
        }
        globalUsedIds.insert(normKey(lvl.id));
        ir.levels.append(lvl);
    }
    std::sort(ir.levels.begin(), ir.levels.end(), [](const AiBuildingLevel &a, const AiBuildingLevel &b) {
        return a.elevationMm < b.elevationMm;
    });
    for (int i = 1; i < ir.levels.size(); ++i) {
        if (ir.levels[i].elevationMm < ir.levels[i - 1].elevationMm + 2500.0) {
            ir.levels[i].elevationMm = ir.levels[i - 1].elevationMm + 3300.0;
        }
    }

    const QString firstSrc = sourcePaths.isEmpty() ? QStringLiteral("DWG") : sourcePaths.first();
    ir.project.code = foundCode.isEmpty()
        ? sanitizeToken(QFileInfo(firstSrc).completeBaseName(), QStringLiteral("DWG-TWIN"))
        : foundCode;
    ir.project.name = foundName.isEmpty()
        ? QStringLiteral("Цифровой двойник (%1)").arg(QFileInfo(firstSrc).fileName())
        : foundName;
    ir.project.stage = foundStage.isEmpty() ? QStringLiteral("Р") : foundStage;
    if (foundStage.isEmpty()) res.assumptions << QStringLiteral("Стадия на чертеже не найдена, принята «Р».");
    if (foundCode.isEmpty()) res.assumptions << QStringLiteral("Шифр на чертеже не найден, взят из имени файла: %1.").arg(ir.project.code);
    if (!opts.projectId.trimmed().isEmpty()) {
        ir.parameters.insert(QStringLiteral("project_id"), opts.projectId.trimmed());
    }
    int totalWallsExtracted = 0;
    int totalOpeningsExtracted = 0;
    if (anyWalls && !ir.grid.x.isEmpty() && !ir.grid.y.isEmpty() && !ir.levels.isEmpty()) {
        const AiGridAxis refX = ir.grid.x.first();
        const AiGridAxis refY = ir.grid.y.first();
        auto uniqueId = [&](const QString &base) {
            QString id = base;
            for (int suf = 2; globalUsedIds.contains(normKey(id)); ++suf) id = QStringLiteral("%1_%2").arg(base).arg(suf);
            globalUsedIds.insert(normKey(id));
            return id;
        };
        auto round1 = [](double v) { return std::round(v * 10.0) / 10.0; };

        QHash<int, QString> wallTypeByThick; // ключ в десятых долях мм: толщина переносится без округления
        auto ensureWallType = [&](double thickMm, const QString &layer) -> QString {
            const int key = static_cast<int>(std::round(qBound(50.0, thickMm, 800.0) * 10.0));
            if (wallTypeByThick.contains(key)) return wallTypeByThick.value(key);
            AiWallType wt;
            wt.id = uniqueId(QStringLiteral("WT_EX_%1").arg(QString::number(key / 10.0, 'g', 6).replace(QLatin1Char('.'), QLatin1Char('_'))));
            wt.thicknessMm = key / 10.0;
            wt.loadBearing = (wt.thicknessMm >= 200.0);
            wt.material = wt.loadBearing ? QStringLiteral("masonry") : QStringLiteral("partition");
            wt.layer = layer.isEmpty() ? QStringLiteral("IR_Стены") : layer;
            ir.wallTypes.append(wt);
            wallTypeByThick.insert(key, wt.id);
            return wt.id;
        };
        auto anchorAt = [&](const Pt &p) {
            AiAxisAnchor a;
            a.axisX = refX.id;
            a.axisY = refY.id;
            a.dxMm = round1(p.x - refX.coordMm);
            a.dyMm = round1(p.y - refY.coordMm);
            a.hasDx = true;
            a.hasDy = true;
            return a;
        };

        QHash<QString, QList<DetectedWall>> placedByLevel;
        int narrowSkipped = 0;
        int doorHeights = 0, windowHeights = 0, sills = 0, unknownSwings = 0;
        QStringList unmarked;
        int repeated = 0;
        for (int idx = 0; idx < sheetWalls.size(); ++idx) {
            const QString lvlId = sheetLevelIds.at(idx);
            QList<DetectedWall> &placed = placedByLevel[normKey(lvlId)];
            for (int wi = 0; wi < sheetWalls.at(idx).size(); ++wi) {
                const DetectedWall &w = sheetWalls.at(idx).at(wi);
                const double wLen = w.lengthMm();
                if (wLen < 150.0) continue;
                // Подложка того же этажа на листе другого раздела не удваивает стену.
                bool dup = false;
                for (const DetectedWall &e : placed) {
                    if (std::abs(e.thicknessMm - w.thicknessMm) <= 20.0 && e.offAxis(w.p1) <= 20.0 && e.offAxis(w.p2) <= 20.0 &&
                        std::min(e.along(w.p1), e.along(w.p2)) >= -50.0 &&
                        std::max(e.along(w.p1), e.along(w.p2)) <= e.lengthMm() + 50.0) {
                        dup = true;
                        break;
                    }
                }
                if (dup) {
                    ++repeated;
                    continue;
                }
                placed.append(w);

                AiBuildingWall bw;
                bw.id = uniqueId(QStringLiteral("W_%1_%2").arg(idx + 1).arg(wi + 1));
                bw.level = lvlId;
                bw.type = ensureWallType(w.thicknessMm, w.layer);
                bw.from = anchorAt(w.p1);
                bw.to = anchorAt(w.p2);
                ir.walls.append(bw);
                ++totalWallsExtracted;

                double lastEnd = -1e9;
                for (const DetectedOpening &o : w.openings) {
                    const double off = round1(o.at.a);
                    const double width = round1(o.at.len());
                    if (off <= 0.0 || off + width > wLen || off < lastEnd + 100.0) {
                        ++narrowSkipped; // простенок уже 100 мм модель не допускает
                        continue;
                    }
                    lastEnd = off + width;
                    const bool window = o.kind == QLatin1String("window");
                    AiBuildingOpening op;
                    op.id = uniqueId(QStringLiteral("OP_%1_%2").arg(idx + 1).arg(totalOpeningsExtracted + 1));
                    op.kind = window ? QStringLiteral("window") : QStringLiteral("door");
                    op.mark = o.mark;
                    if (op.mark.isEmpty()) unmarked << op.id;
                    op.hostWallId = bw.id;
                    op.offsetMm = off;
                    op.widthMm = width;
                    op.heightMm = o.heightMm > 0.0 ? o.heightMm : (window ? 1500.0 : 2100.0);
                    op.sillMm = o.sillMm >= 0.0 ? o.sillMm : (window ? 900.0 : 0.0);
                    op.swing = !o.swing.isEmpty() ? o.swing : (window ? QStringLiteral("fixed") : QString());
                    if (o.heightMm <= 0.0) ++(window ? windowHeights : doorHeights);
                    if (window && o.sillMm < 0.0) ++sills;
                    if (op.swing.isEmpty()) ++unknownSwings;
                    ir.openings.append(op);
                    ++totalOpeningsExtracted;
                }
            }
        }
        if (doorHeights > 0) res.assumptions << QStringLiteral("Высота дверей на плане не указана, принята 2100 мм: %1 шт.").arg(doorHeights);
        if (windowHeights > 0) res.assumptions << QStringLiteral("Высота окон на плане не указана, принята 1500 мм: %1 шт.").arg(windowHeights);
        if (sills > 0) res.assumptions << QStringLiteral("Высота подоконника на плане не указана, принята 900 мм: %1 шт.").arg(sills);
        if (!ir.wallTypes.isEmpty()) res.assumptions << QStringLiteral("Несущие стены и материал определены только по толщине: от 200 мм - несущая.");
        if (unknownSwings > 0) res.warnings.append(QStringLiteral("Сторона открывания не распознана, swing оставлен пустым: дверей %1.").arg(unknownSwings));
        if (!unmarked.isEmpty()) {
            res.warnings.append(QStringLiteral("Марки проёмов на чертеже не найдены, оставлены пустыми: %1%2.")
                                    .arg(unmarked.mid(0, 20).join(QStringLiteral(", ")), unmarked.size() > 20 ? QStringLiteral(" и ещё %1").arg(unmarked.size() - 20) : QString()));
        }
        if (narrowSkipped > 0) {
            res.warnings.append(QStringLiteral("Проёмы за пределами стены или с простенком уже 100 мм пропущены: %1 шт.").arg(narrowSkipped));
        }
        if (repeated > 0) {
            res.warnings.append(QStringLiteral("Стены, повторённые на листах одного этажа, учтены один раз: %1 шт.").arg(repeated));
        }
    }

    if (mechDomain) {
        const MechModel mech = buildMechModel(extractedPayloads);
        if (mech.nodes.isEmpty()) {
            res.error = QStringLiteral("На листе не найдены позиции и спецификация: модель mech_assembly_v1 построить не из чего.");
            return res;
        }
        ir.rooms.clear();
        ir.levels.clear();
        ir.nodes = mech.nodes;
        ir.constraints = mech.constraints;
        ir.domainDataExtra = mech.domainData;
        ir.grid.x = mech.datumsX;
        ir.grid.y = mech.datumsY;
        ir.project.standardsProfile = QStringLiteral("ISO_ESKD");
        ir.parameters.insert(QStringLiteral("spec_parts_count"), mech.specParts);
        ir.parameters.insert(QStringLiteral("positioned_parts_count"), mech.positioned);
        res.warnings += mech.warnings;
    }

    if (!mechDomain) {
        if (ir.levels.size() > 1) res.assumptions << QStringLiteral("Отметки этажей на планах не указаны, шаг этажей принят 3300 мм.");
        res.assumptions << QStringLiteral("Высота помещений и толщина плит на плане не указаны и оставлены нулевыми (не заданы).");
        if (!anyWalls && ir.rooms.isEmpty() && !axesFound) {
            res.warnings.append(QStringLiteral("На чертеже не распознаны ни стены, ни помещения, ни оси: модель практически пуста. Стены ищутся на слоях со словами СТЕН, ПЕРЕГОРОД, WALL, PARTIT; проверьте слои и единицы (units)."));
        } else if (!anyWalls) {
            res.warnings.append(QStringLiteral("Стены на чертеже не распознаны: проверьте слои и единицы (units)."));
        }
    }
    if (!res.assumptions.isEmpty()) {
        ir.parameters.insert(QStringLiteral("extraction_assumptions"), QJsonArray::fromStringList(res.assumptions));
    }
    ir.parameters.insert(QStringLiteral("extracted_from_dwg"), true);
    ir.parameters.insert(QStringLiteral("extracted_sources_count"), extractedPayloads.size());
    ir.parameters.insert(QStringLiteral("extracted_contours_count"), totalContoursExtracted);
    ir.parameters.insert(QStringLiteral("extracted_tables_count"), totalTablesExtracted);
    ir.parameters.insert(QStringLiteral("extracted_block_groups_count"), totalBlockGroups);
    ir.parameters.insert(QStringLiteral("extracted_walls_count"), totalWallsExtracted);
    ir.parameters.insert(QStringLiteral("extracted_openings_count"), totalOpeningsExtracted);

    // Choose domain so both AEC plans (>=2 axes per direction) and bare/sparse DWGs pass validate()
    ir.domain = mechDomain ? QStringLiteral("mech_assembly_v1")
        : (ir.grid.x.size() >= 2 && ir.grid.y.size() >= 2)
        ? QStringLiteral("aec_building_v1")
        : QStringLiteral("generic");

    const QString modelSha = ir.computeModelSha256();

    QSet<QString> usedArtIds;
    QSet<QString> usedArtPaths;
    for (int idx = 0; idx < extractedPayloads.size(); ++idx) {
        const QJsonObject payload = extractedPayloads.at(idx);
        const QString srcPath = idx < sourcePaths.size()
            ? sourcePaths.at(idx)
            : payload.value(QStringLiteral("file_path")).toString();

        AiTwinArtifact art;
        QString lid = QStringLiteral("dwg_%1").arg(sanitizeToken(QFileInfo(srcPath).completeBaseName(), QString::number(idx + 1)));
        const QString baseLid = lid;
        int suf = 2;
        while (usedArtIds.contains(normKey(lid))) {
            lid = QStringLiteral("%1_%2").arg(baseLid).arg(suf++);
        }
        usedArtIds.insert(normKey(lid));
        art.logicalId = lid;

        QString artPath = makeArtifactPath(srcPath, baseRoot);
        if (usedArtPaths.contains(normKey(artPath))) {
            artPath = QStringLiteral("%1#%2").arg(artPath).arg(idx + 1);
        }
        usedArtPaths.insert(normKey(artPath));
        art.path = artPath;

        art.kind = inferArtifactKind(srcPath, payload, opts.discipline);
        art.sourceIrSha256 = modelSha;
        QString fSha = payload.value(QStringLiteral("file_sha256")).toString().trimmed().toLower();
        if (fSha.isEmpty() && !srcPath.isEmpty() && QFileInfo::exists(srcPath)) {
            fSha = computeFileSha256(srcPath);
        }
        art.fileSha256 = fSha;
        art.status = QStringLiteral("in_sync");
        art.extra.insert(QStringLiteral("role"), QStringLiteral("source"));
        ir.artifacts.append(art);
    }

    const QJsonObject outJson = ir.toJson(true);
    AiBuildingIr verifiedIr;
    QString rtErr;
    if (!AiBuildingIr::fromJson(outJson, verifiedIr, &rtErr)) {
        res.error = QStringLiteral("Внутренняя ошибка сериализации извлечённого project_twin.json: %1").arg(rtErr);
        return res;
    }

    const AiIrValidationReport valRep = verifiedIr.validate();
    if (!valRep.ok) {
        QStringList errs;
        for (int i = 0; i < std::min<int>(3, valRep.errors.size()); ++i) {
            errs.append(valRep.errors.at(i).message);
        }
        res.error = QStringLiteral("Извлечённый project_twin не прошёл валидацию (%1): %2")
                        .arg(valRep.errors.size()).arg(errs.join(QStringLiteral("; ")));
        return res;
    }

    if (opts.writeOutput) {
        const QString outPath = opts.outputPath.trimmed();
        if (outPath.isEmpty()) {
            res.error = QStringLiteral("Для записи результата требуется непустой output_path.");
            return res;
        }
        if (!AiProjectTwinSync::mayWriteTwinTo(outPath, verifiedIr, opts.replaceExisting, &res.error, true)) return res;
        const QFileInfo fi(outPath);
        if (!fi.absoluteDir().exists() && !QDir().mkpath(fi.absolutePath())) {
            res.error = QStringLiteral("Не удалось создать каталог для output_path: %1").arg(QDir::toNativeSeparators(fi.absolutePath()));
            return res;
        }
        QSaveFile sf(fi.absoluteFilePath());
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            res.error = QStringLiteral("Не удалось открыть output_path для записи: %1").arg(sf.errorString());
            return res;
        }
        const QByteArray bytes = QJsonDocument(outJson).toJson(QJsonDocument::Indented);
        if (sf.write(bytes) != bytes.size() || !AiFileBoundaryPolicy::commitChecked(sf)) {
            res.error = QStringLiteral("Не удалось сохранить project_twin.json: %1").arg(sf.errorString());
            return res;
        }
        res.writtenPath = fi.absoluteFilePath();
    }

    res.ir = verifiedIr;
    res.twinJson = outJson;
    res.ok = true;
    return res;
}
