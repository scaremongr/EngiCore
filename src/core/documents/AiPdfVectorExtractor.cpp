#include "AiPdfVectorExtractor.h"

#include "AiFileBoundaryPolicy.h"
#include "AiPdfObjects.h"
#include "AiPdfDocumentReader.h"
#include "AiToolCancellation.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QPdfDocument>
#include <QRegularExpression>
#include <QSet>
#include <QTransform>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <climits>
#include <cstring>
#include <functional>
#include <memory>

using namespace AiPdfObjects;

namespace {

constexpr double kMmPerPt = 25.4 / 72.0;
constexpr int kMaxEntities = 1500000;

// ── Fonts ───────────────────────────────────────────────────────────────────
struct PdfFont
{
    bool composite = false;
    QHash<int, QString> toUnicode;
    QHash<int, double> widths; // 1/1000 em
    double defaultWidth = 500.0;
    double widthScale = 0.001;
};

QString glyphNameToUnicode(const QByteArray &n)
{
    static const QHash<QByteArray, QChar> names = {
        {"space", ' '}, {"exclam", '!'}, {"quotedbl", '"'}, {"numbersign", '#'}, {"dollar", '$'}, {"percent", '%'},
        {"ampersand", '&'}, {"quotesingle", '\''}, {"parenleft", '('}, {"parenright", ')'}, {"asterisk", '*'},
        {"plus", '+'}, {"comma", ','}, {"hyphen", '-'}, {"minus", QChar(0x2212)}, {"period", '.'}, {"slash", '/'},
        {"zero", '0'}, {"one", '1'}, {"two", '2'}, {"three", '3'}, {"four", '4'}, {"five", '5'}, {"six", '6'},
        {"seven", '7'}, {"eight", '8'}, {"nine", '9'}, {"colon", ':'}, {"semicolon", ';'}, {"less", '<'},
        {"equal", '='}, {"greater", '>'}, {"question", '?'}, {"at", '@'}, {"bracketleft", '['}, {"backslash", '\\'},
        {"bracketright", ']'}, {"underscore", '_'}, {"bar", '|'}, {"degree", QChar(0x00B0)}, {"plusminus", QChar(0x00B1)},
        {"Oslash", QChar(0x00D8)}, {"oslash", QChar(0x00F8)}, {"multiply", QChar(0x00D7)}, {"endash", QChar(0x2013)},
        {"emdash", QChar(0x2014)}, {"guillemotleft", QChar(0x00AB)}, {"guillemotright", QChar(0x00BB)},
        {"afii61352", QChar(0x2116)}};
    const auto it = names.constFind(n);
    if (it != names.constEnd()) return QString(*it);
    if (n.size() == 1) return QString::fromLatin1(n);
    if (n.startsWith("uni") && n.size() >= 7) {
        bool ok = false;
        const int v = n.mid(3, 4).toInt(&ok, 16);
        return ok ? QString(QChar(v)) : QString();
    }
    if (n.startsWith("afii")) {
        const int a = n.mid(4).toInt();
        if (a == 10023) return QString(QChar(0x0401));
        if (a == 10071) return QString(QChar(0x0451));
        if (a >= 10017 && a <= 10022) return QString(QChar(0x0410 + a - 10017));
        if (a >= 10024 && a <= 10049) return QString(QChar(0x0416 + a - 10024));
        if (a >= 10065 && a <= 10070) return QString(QChar(0x0430 + a - 10065));
        if (a >= 10072 && a <= 10097) return QString(QChar(0x0436 + a - 10072));
    }
    return {};
}

int codeOf(const QByteArray &s)
{
    int v = 0;
    for (char c : s) v = (v << 8) | quint8(c);
    return v;
}

QString utf16be(const QByteArray &s)
{
    QString out;
    for (int i = 0; i + 1 < s.size(); i += 2) out.append(QChar((quint8(s.at(i)) << 8) | quint8(s.at(i + 1))));
    return out;
}

QString pdfText(const QByteArray &b)
{
    if (b.startsWith("\xFE\xFF")) return utf16be(b.mid(2));
    return b.startsWith("\xEF\xBB\xBF") ? QString::fromUtf8(b.mid(3)) : QString::fromLatin1(b);
}

void parseToUnicode(const QByteArray &cmap, QHash<int, QString> &map)
{
    PdfLexer lx(cmap);
    while (!lx.atEnd()) {
        const PdfObj o = lx.next(false);
        if (o.type != PdfObj::Op) continue;
        if (o.bytes == "beginbfchar") {
            while (!lx.atEnd()) {
                const PdfObj a = lx.next(false);
                if (a.type != PdfObj::Str) break;
                map.insert(codeOf(a.bytes), utf16be(lx.next(false).bytes));
            }
        } else if (o.bytes == "beginbfrange") {
            while (!lx.atEnd()) {
                const PdfObj a = lx.next(false);
                if (a.type != PdfObj::Str) break;
                const PdfObj b = lx.next(false), d = lx.next(false);
                const int lo = codeOf(a.bytes), hi = qMin(codeOf(b.bytes), lo + 0xFFFF);
                QString base = utf16be(d.bytes);
                for (int c = lo; c <= hi; ++c) {
                    if (d.type == PdfObj::Array) {
                        if (c - lo < d.array.size()) map.insert(c, utf16be(d.array.at(c - lo).bytes));
                    } else if (!base.isEmpty()) {
                        QString u = base;
                        u[u.size() - 1] = QChar(u.at(u.size() - 1).unicode() + (c - lo));
                        map.insert(c, u);
                    }
                }
            }
        }
    }
}

PdfFont loadFont(PdfFile &file, const PdfObj &fd)
{
    PdfFont f;
    const PdfObj tu = file.get(fd, "ToUnicode");
    if (tu.type == PdfObj::Stream) parseToUnicode(file.decode(tu), f.toUnicode);
    f.composite = file.get(fd, "Subtype").isName("Type0");
    if (f.composite) {
        const PdfObj desc = file.get(fd, "DescendantFonts");
        const PdfObj cid = desc.array.isEmpty() ? PdfObj() : file.resolve(desc.array.first());
        f.defaultWidth = file.num(cid, "DW", 1000.0);
        const QList<PdfObj> w = file.get(cid, "W").array;
        for (int i = 0; i + 1 < w.size();) {
            const int first = int(file.resolve(w.at(i)).num);
            const PdfObj second = file.resolve(w.at(i + 1));
            if (second.type == PdfObj::Array) {
                for (int k = 0; k < second.array.size(); ++k) f.widths.insert(first + k, file.resolve(second.array.at(k)).num);
                i += 2;
            } else if (i + 2 < w.size()) {
                const double v = file.resolve(w.at(i + 2)).num;
                for (int c = first; c <= int(second.num) && c - first < 65536; ++c) f.widths.insert(c, v);
                i += 3;
            } else {
                break;
            }
        }
        return f;
    }
    const PdfObj enc = file.get(fd, "Encoding");
    const bool ansi = enc.isName("WinAnsiEncoding") || file.get(enc, "BaseEncoding").isName("WinAnsiEncoding") ||
                      !file.get(fd, "FontDescriptor").hasDict();
    static const ushort cp1252[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
                                      0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
    for (int c = 32; c < 256; ++c) {
        if (f.toUnicode.contains(c)) continue;
        if (c < 127) f.toUnicode.insert(c, QString(QChar(c)));
        else if (ansi && c >= 160) f.toUnicode.insert(c, QString(QChar(c)));
        else if (ansi && c >= 128 && c < 160 && cp1252[c - 128]) f.toUnicode.insert(c, QString(QChar(cp1252[c - 128])));
    }
    if (tu.type != PdfObj::Stream) {
        int code = 0;
        for (const PdfObj &d : file.get(enc, "Differences").array) {
            if (d.isNum()) { code = int(d.num); continue; }
            const QString u = glyphNameToUnicode(d.bytes);
            if (u.isEmpty()) f.toUnicode.remove(code); else f.toUnicode.insert(code, u);
            ++code;
        }
    }
    const int first = int(file.num(fd, "FirstChar", 0));
    const QList<PdfObj> w = file.get(fd, "Widths").array;
    for (int i = 0; i < w.size(); ++i) f.widths.insert(first + i, file.resolve(w.at(i)).num);
    f.defaultWidth = file.get(fd, "BaseFont").bytes.contains("Courier") ? 600.0
                   : file.num(file.get(fd, "FontDescriptor"), "MissingWidth", 500.0);
    const PdfObj fm = file.get(fd, "FontMatrix"); // Type 3
    if (!fm.array.isEmpty()) f.widthScale = qAbs(file.resolve(fm.array.first()).num);
    return f;
}

// ── Content interpreter ─────────────────────────────────────────────────────
struct Paint
{
    QRgb color = 0xFF000000;
    QByteArray space = "DeviceGray";
};

struct ClipArea
{
    QList<QList<QPointF>> rings; // Page mm
    bool evenOdd = false;
    QRectF box;

    bool contains(QPointF p) const
    {
        int winding = 0, crossings = 0;
        for (const QList<QPointF> &r : rings) {
            for (qsizetype i = 0, j = r.size() - 1; i < r.size(); j = i++) {
                const QPointF &a = r.at(j), &b = r.at(i);
                if ((a.y() > p.y()) == (b.y() > p.y())) continue;
                if (a.x() + (p.y() - a.y()) * (b.x() - a.x()) / (b.y() - a.y()) <= p.x()) continue;
                ++crossings;
                winding += b.y() > a.y() ? 1 : -1;
            }
        }
        return evenOdd ? (crossings & 1) != 0 : winding != 0;
    }
};

struct GState
{
    QTransform ctm;
    double lineWidth = 1.0;
    bool dashed = false;
    Paint stroke, fill;
    QRectF clip;             // Page mm
    QList<std::shared_ptr<const ClipArea>> clipAreas; // Clips that are not upright rectangles
    const PdfFont *font = nullptr;
    double fontSize = 0.0, charSpace = 0.0, wordSpace = 0.0, hScale = 1.0, leading = 0.0, rise = 0.0;
    int renderMode = 0;
};

struct SubPath
{
    QList<QPointF> pts; // Page mm
    bool closed = false;
    bool onlyCurves = true;      // No straight side: a candidate for a circle or an arc
    int curves = 0;
    QList<int> knots;            // Index of the last point of each curve in pts
};

struct TextRun
{
    QPointF start, end;
    double angle = 0.0, em = 0.0, widthFactor = 1.0;
    QString text, source;
    QRgb color = 0xFF000000;
};

class Interpreter
{
public:
    Interpreter(PdfFile &file, const AiPdfVectorRequest &req, AiPdfVectorPage &out) : f(file), r(req), o(out) {}

    void run(const PageNode &page, const QTransform &toMm)
    {
        gs.ctm = toMm;
        gs.clip = QRectF(QPointF(0, 0), o.pageMm);
        QByteArray data;
        const PdfObj c = f.get(page.dict, "Contents");
        bool ok = true;
        if (c.type == PdfObj::Stream) {
            data = f.decode(c, &ok);
            damaged = damaged || !ok;
        }
        for (const PdfObj &part : c.array) {
            data += f.decode(f.resolve(part), &ok) + '\n';
            damaged = damaged || !ok;
        }
        execute(data, page.resources, 0);
        flushText();
        drawAnnotations(page, toMm);
        flushText();
    }

    /// Layers that are off when the document is opened.
    void readHiddenLayers()
    {
        const PdfObj props = f.get(f.resolve(f.trailer().value("Root")), "OCProperties");
        const PdfObj d = f.get(props, "D");
        const PdfObj groups = f.get(props, "OCGs"), on = f.get(d, "ON"), off = f.get(d, "OFF");
        if (f.get(d, "BaseState").isName("OFF")) {
            for (const PdfObj &g : groups.array) hiddenGroups.insert(int(g.num));
            for (const PdfObj &g : on.array) hiddenGroups.remove(int(g.num));
        }
        for (const PdfObj &g : off.array) hiddenGroups.insert(int(g.num));
    }

    QList<TextRun> runs;
    int undecodable = 0;
    int visibleGlyphs = 0;
    bool damaged = false;
    bool cancelled = false;
    bool truncated = false;
    int annotationsWithoutLook = 0;

private:
    /// `oc` is the raw value of /OC: a layer or a membership dictionary (ISO 32000-1, 8.11.2).
    bool isHidden(const PdfObj &oc)
    {
        if (oc.type == PdfObj::Null || hiddenGroups.isEmpty()) return false;
        const PdfObj d = f.resolve(oc);
        if (f.get(d, "Type").isName("OCMD")) {
            const PdfObj raw = d.dict.value("OCGs"), list = f.resolve(raw);
            const QList<PdfObj> groups = list.type == PdfObj::Array ? list.array : QList<PdfObj>{raw};
            int shown = 0, all = 0;
            for (const PdfObj &g : groups) {
                if (g.type != PdfObj::Ref) continue;
                ++all;
                shown += !hiddenGroups.contains(int(g.num));
            }
            if (all == 0) return false;
            const QByteArray policy = f.get(d, "P").bytes;
            const bool visible = policy == "AllOn" ? shown == all : policy == "AnyOff" ? shown < all
                               : policy == "AllOff" ? shown == 0 : shown > 0;
            if (!visible) for (const PdfObj &g : groups) nameHidden(g);
            return !visible;
        }
        if (oc.type != PdfObj::Ref || !hiddenGroups.contains(int(oc.num))) return false;
        nameHidden(oc);
        return true;
    }

    void nameHidden(const PdfObj &g)
    {
        if (g.type != PdfObj::Ref || !hiddenGroups.contains(int(g.num))) return;
        const QString n = pdfText(f.get(f.resolve(g), "Name").bytes);
        if (!o.hiddenLayers.contains(n)) o.hiddenLayers.append(n);
    }

    /// Comments, stamps and field values are drawn from their appearance streams.
    void drawAnnotations(const PageNode &page, const QTransform &toMm)
    {
        const PdfObj annots = f.get(page.dict, "Annots");
        for (const PdfObj &ref : annots.array) {
            if (cancelled || truncated) return;
            const PdfObj a = f.resolve(ref);
            const int flags = int(f.num(a, "F", 0));
            const PdfObj sub = f.get(a, "Subtype");
            if (!a.hasDict() || (flags & (2 | 32)) || sub.isName("Popup") || isHidden(a.dict.value("OC"))) continue;
            PdfObj look = f.get(f.get(a, "AP"), "N");
            if (look.type == PdfObj::Dict) look = f.get(look, f.get(a, "AS").bytes.constData());
            const QList<PdfObj> rc = f.get(a, "Rect").array, bb = f.get(look, "BBox").array, mx = f.get(look, "Matrix").array;
            if (look.type != PdfObj::Stream || rc.size() < 4 || bb.size() < 4) {
                annotationsWithoutLook += !sub.isName("Link") && !sub.isName("Widget");
                continue;
            }
            double v[6];
            for (int i = 0; i < 4; ++i) v[i] = f.resolve(bb.at(i)).num;
            const QRectF box = QRectF(QPointF(v[0], v[1]), QPointF(v[2], v[3])).normalized();
            for (int i = 0; i < 4; ++i) v[i] = f.resolve(rc.at(i)).num;
            const QRectF rect = QRectF(QPointF(v[0], v[1]), QPointF(v[2], v[3])).normalized();
            QTransform m;
            if (mx.size() == 6) {
                for (int i = 0; i < 6; ++i) v[i] = f.resolve(mx.at(i)).num;
                m = QTransform(v[0], v[1], v[2], v[3], v[4], v[5]);
            }
            const QRectF turned = m.mapRect(box);
            if (turned.width() <= 0.0 || turned.height() <= 0.0) continue;
            const double sx = rect.width() / turned.width(), sy = rect.height() / turned.height();
            const QTransform fit(sx, 0, 0, sy, rect.left() - turned.left() * sx, rect.top() - turned.top() * sy);
            gs = GState();
            gs.ctm = m * fit * toMm;
            gs.clip = QRectF(QPointF(0, 0), o.pageMm);
            SubPath edge;
            edge.pts = {gs.ctm.map(box.topLeft()), gs.ctm.map(box.topRight()), gs.ctm.map(box.bottomRight()), gs.ctm.map(box.bottomLeft())};
            edge.closed = true;
            applyClip({edge}, false);
            bool ok = true;
            const QByteArray body = f.decode(look, &ok);
            damaged = damaged || !ok;
            const PdfObj res = f.get(look, "Resources");
            execute(body, res.hasDict() ? res : page.resources, 1);
            ++o.annotationsDrawn;
        }
    }

    void execute(const QByteArray &data, const PdfObj &res, int depth)
    {
        PdfLexer lx(data);
        QList<PdfObj> a;
        QList<GState> stack;
        QStringList layers; // one entry per open marked-content level
        QList<SubPath> path;
        QPointF cur;
        int pendingClip = 0;
        QTransform tm, tlm;
        int counter = 0;
        const QString outerLayer = layer;
        const bool outerHidden = hidden;
        QList<bool> hiddenLevels;

        auto n = [&](int i) { return i < a.size() ? a.at(i).num : 0.0; };
        auto map = [&](double x, double y) { return gs.ctm.map(QPointF(x, y)); };
        auto moveTo = [&](QPointF p) { path.append(SubPath{{map(p.x(), p.y())}}); cur = p; };
        auto lineTo = [&](QPointF p) {
            if (path.isEmpty()) { moveTo(p); return; }
            if (path.last().closed) path.append(SubPath{{path.last().pts.first()}});
            path.last().pts.append(map(p.x(), p.y()));
            path.last().onlyCurves = false;
            cur = p;
        };
        auto curveTo = [&](QPointF c1, QPointF c2, QPointF e) {
            if (path.isEmpty()) moveTo(c1);
            if (path.last().closed) path.append(SubPath{{path.last().pts.first()}});
            ++path.last().curves;
            flatten(path.last().pts, path.last().pts.last(), map(c1.x(), c1.y()), map(c2.x(), c2.y()), map(e.x(), e.y()), 0);
            path.last().knots.append(int(path.last().pts.size()) - 1);
            ++o.curvesFlattened;
            cur = e;
        };
        auto closePath = [&]() { if (!path.isEmpty()) path.last().closed = true; };
        auto finish = [&](bool stroke, bool fill) {
            if (stroke || fill) paintPath(path, stroke, fill);
            if (pendingClip) applyClip(path, pendingClip == 2);
            pendingClip = 0;
            path.clear();
        };
        auto show = [&](const QByteArray &s) { showText(s, tm); };
        auto nextLine = [&](double tx, double ty) { tlm = QTransform(1, 0, 0, 1, tx, ty) * tlm; tm = tlm; };

        while (!lx.atEnd()) {
            if ((++counter & 0x3FFF) == 0 && AiToolCancellation::isCancelled()) { cancelled = true; }
            if (cancelled || truncated) return;
            const PdfObj t = lx.next(false);
            if (t.type != PdfObj::Op) { a.append(t); if (a.size() > 512) a.removeFirst(); continue; }
            const QByteArray &op = t.bytes;

            if (op == "m") moveTo({n(0), n(1)});
            else if (op == "l") lineTo({n(0), n(1)});
            else if (op == "c") curveTo({n(0), n(1)}, {n(2), n(3)}, {n(4), n(5)});
            else if (op == "v") curveTo(cur, {n(0), n(1)}, {n(2), n(3)});
            else if (op == "y") curveTo({n(0), n(1)}, {n(2), n(3)}, {n(2), n(3)});
            else if (op == "h") closePath();
            else if (op == "re") {
                const double x = n(0), y = n(1), w = n(2), h = n(3);
                path.append(SubPath{{map(x, y), map(x + w, y), map(x + w, y + h), map(x, y + h)}, true, false});
                cur = {x, y};
            }
            else if (op == "S") finish(true, false);
            else if (op == "s") { closePath(); finish(true, false); }
            else if (op == "f" || op == "F" || op == "f*") finish(false, true);
            else if (op == "B" || op == "B*") finish(true, true);
            else if (op == "b" || op == "b*") { closePath(); finish(true, true); }
            else if (op == "n") finish(false, false);
            else if (op == "W" || op == "W*") pendingClip = op == "W" ? 1 : 2;
            else if (op == "q") {
                if (stack.size() < 10000) stack.append(gs);
                else damaged = true; // real pages nest a few dozen states
            }
            else if (op == "Q") { if (!stack.isEmpty()) gs = stack.takeLast(); }
            else if (op == "cm") gs.ctm = QTransform(n(0), n(1), n(2), n(3), n(4), n(5)) * gs.ctm;
            else if (op == "w") gs.lineWidth = n(0);
            else if (op == "d") gs.dashed = !a.isEmpty() && isDash(a.first());
            else if (op == "gs") {
                const PdfObj eg = f.get(f.get(res, "ExtGState"), a.isEmpty() ? "" : a.first().bytes.constData());
                if (eg.dict.contains("LW")) gs.lineWidth = f.num(eg, "LW", gs.lineWidth);
                const PdfObj dd = f.get(eg, "D");
                if (dd.type == PdfObj::Array && !dd.array.isEmpty()) gs.dashed = isDash(f.resolve(dd.array.first()));
            }
            else if (op == "g" || op == "G") setColor(op == "G", "DeviceGray", a);
            else if (op == "rg" || op == "RG") setColor(op == "RG", "DeviceRGB", a);
            else if (op == "k" || op == "K") setColor(op == "K", "DeviceCMYK", a);
            else if (op == "cs" || op == "CS") {
                Paint &pt = op == "CS" ? gs.stroke : gs.fill;
                pt.space = colorSpace(res, a.isEmpty() ? PdfObj() : a.first());
                pt.color = 0xFF000000;
            }
            else if (op == "sc" || op == "scn") setColor(false, gs.fill.space, a);
            else if (op == "SC" || op == "SCN") setColor(true, gs.stroke.space, a);
            else if (op == "BT") { tm = tlm = QTransform(); }
            else if (op == "Tf") {
                const QByteArray key = a.isEmpty() ? QByteArray() : a.first().bytes;
                gs.font = font(res, key);
                gs.fontSize = n(1);
            }
            else if (op == "Tm") { tlm = QTransform(n(0), n(1), n(2), n(3), n(4), n(5)); tm = tlm; }
            else if (op == "Td") nextLine(n(0), n(1));
            else if (op == "TD") { gs.leading = -n(1); nextLine(n(0), n(1)); }
            else if (op == "T*") nextLine(0, -gs.leading);
            else if (op == "TL") gs.leading = n(0);
            else if (op == "Tc") gs.charSpace = n(0);
            else if (op == "Tw") gs.wordSpace = n(0);
            else if (op == "Tz") gs.hScale = n(0) / 100.0;
            else if (op == "Ts") gs.rise = n(0);
            else if (op == "Tr") gs.renderMode = int(n(0));
            else if (op == "Tj") { if (!a.isEmpty()) show(a.last().bytes); }
            else if (op == "'") { nextLine(0, -gs.leading); if (!a.isEmpty()) show(a.last().bytes); }
            else if (op == "\"") {
                gs.wordSpace = n(0);
                gs.charSpace = n(1);
                nextLine(0, -gs.leading);
                if (!a.isEmpty()) show(a.last().bytes);
            }
            else if (op == "TJ") {
                for (const PdfObj &e : a.isEmpty() ? QList<PdfObj>() : a.last().array) {
                    if (e.type == PdfObj::Str) show(e.bytes);
                    else if (e.isNum()) tm = QTransform(1, 0, 0, 1, -e.num / 1000.0 * gs.fontSize * gs.hScale, 0) * tm;
                }
            }
            else if (op == "BDC" || op == "BMC") {
                layers.append(layer);
                hiddenLevels.append(hidden);
                if (op == "BDC" && a.size() >= 2 && a.at(0).isName("OC") && a.at(1).type == PdfObj::Name) {
                    const PdfObj raw = f.get(res, "Properties").dict.value(a.at(1).bytes);
                    const QByteArray nm = f.get(f.resolve(raw), "Name").bytes;
                    if (!nm.isEmpty()) layer = pdfText(nm);
                    hidden = hidden || isHidden(raw);
                }
            }
            else if (op == "EMC") { if (!layers.isEmpty()) { layer = layers.takeLast(); hidden = hiddenLevels.takeLast(); } }
            else if (op == "Do") {
                const PdfObj x = f.get(f.get(res, "XObject"), a.isEmpty() ? "" : a.first().bytes.constData());
                if (hidden || isHidden(x.dict.value("OC"))) {
                    // Switched off: neither drawn nor counted.
                } else if (f.get(x, "Subtype").isName("Image")) {
                    ++o.rasterImagesCount;
                } else if (x.type == PdfObj::Stream && --formsLeft < 0) {
                    damaged = true; // drawings nested in each other without end
                } else if (x.type == PdfObj::Stream && depth < 16) {
                    const GState saved = gs;
                    const QList<PdfObj> mx = f.get(x, "Matrix").array;
                    if (mx.size() == 6) {
                        double v[6];
                        for (int i = 0; i < 6; ++i) v[i] = f.resolve(mx.at(i)).num;
                        gs.ctm = QTransform(v[0], v[1], v[2], v[3], v[4], v[5]) * gs.ctm;
                    }
                    const QList<PdfObj> bb = f.get(x, "BBox").array;
                    if (bb.size() == 4) {
                        double v[4];
                        for (int i = 0; i < 4; ++i) v[i] = f.resolve(bb.at(i)).num;
                        applyClip({SubPath{{map(v[0], v[1]), map(v[2], v[1]), map(v[2], v[3]), map(v[0], v[3])}, true, false}}, false);
                    }
                    bool ok = true;
                    const QByteArray body = f.decode(x, &ok);
                    damaged = damaged || !ok;
                    const PdfObj own = f.get(x, "Resources");
                    execute(body, own.hasDict() ? own : res, depth + 1);
                    gs = saved;
                }
            }
            else if (op == "BI") {
                o.rasterImagesCount += !hidden;
                skipInlineImage(lx, data);
            }
            a.clear();
        }
        layer = outerLayer;
        hidden = outerHidden;
    }

    int formsLeft = 1000000;

    static void skipInlineImage(PdfLexer &lx, const QByteArray &data)
    {
        qsizetype p = data.indexOf("ID", lx.pos());
        while (p >= 0) {
            p = data.indexOf("EI", p + 2);
            if (p < 0) break;
            const bool before = PdfLexer::isSpace(data.at(p - 1));
            const bool after = p + 2 >= data.size() || PdfLexer::isSpace(data.at(p + 2));
            if (before && after) { lx.seek(p + 2); return; }
        }
        lx.seek(data.size());
    }

    bool isDash(const PdfObj &arr)
    {
        for (const PdfObj &e : arr.array) {
            if (f.resolve(e).num > 0.0) return true;
        }
        return false;
    }

    QByteArray colorSpace(const PdfObj &res, const PdfObj &nameObj)
    {
        PdfObj cs = nameObj;
        const PdfObj named = f.get(f.get(res, "ColorSpace"), nameObj.bytes.constData());
        if (named.type != PdfObj::Null) cs = named;
        if (cs.type == PdfObj::Name) return cs.bytes;
        if (cs.array.isEmpty()) return "DeviceGray";
        const QByteArray kind = f.resolve(cs.array.first()).bytes;
        if (kind == "ICCBased" && cs.array.size() > 1) {
            const int comps = int(f.num(f.resolve(cs.array.at(1)), "N", 3));
            return comps == 1 ? "DeviceGray" : comps == 4 ? "DeviceCMYK" : "DeviceRGB";
        }
        return kind;
    }

    void setColor(bool stroke, const QByteArray &space, const QList<PdfObj> &a)
    {
        QList<double> v;
        for (const PdfObj &e : a) {
            if (e.isNum()) v.append(qBound(0.0, e.num, 1.0));
        }
        Paint &pt = stroke ? gs.stroke : gs.fill;
        pt.space = space;
        if (v.isEmpty()) return; // pattern
        auto c = [](double x) { return qRound(x * 255.0); };
        if (space == "Separation" || space == "DeviceN") pt.color = qRgb(c(1 - v[0]), c(1 - v[0]), c(1 - v[0]));
        else if (space == "Indexed") pt.color = 0xFF000000;
        else if (v.size() >= 4) pt.color = qRgb(c((1 - v[0]) * (1 - v[3])), c((1 - v[1]) * (1 - v[3])), c((1 - v[2]) * (1 - v[3])));
        else if (v.size() == 3) pt.color = qRgb(c(v[0]), c(v[1]), c(v[2]));
        else pt.color = qRgb(c(v[0]), c(v[0]), c(v[0]));
    }

    const PdfFont *font(const PdfObj &res, const QByteArray &key)
    {
        const PdfObj fonts = f.get(res, "Font");
        const PdfObj ref = fonts.dict.value(key);
        const QByteArray id = ref.type == PdfObj::Ref ? "R" + QByteArray::number(int(ref.num)) : serialize(ref);
        auto it = mFonts.find(id);
        if (it == mFonts.end()) it = mFonts.insert(id, std::make_shared<PdfFont>(loadFont(f, f.resolve(ref))));
        return it->get();
    }

    void flatten(QList<QPointF> &pts, QPointF p0, QPointF c1, QPointF c2, QPointF p3, int depth)
    {
        const QPointF d = p3 - p0;
        const double len = std::hypot(d.x(), d.y());
        auto dist = [&](QPointF c) {
            if (len < 1e-9) return std::hypot(c.x() - p0.x(), c.y() - p0.y());
            const double u = ((c.x() - p0.x()) * d.x() + (c.y() - p0.y()) * d.y()) / (len * len);
            if (u < 0.0 || u > 1.0) return qMin(std::hypot(c.x() - p0.x(), c.y() - p0.y()), std::hypot(c.x() - p3.x(), c.y() - p3.y()));
            return qAbs((c.x() - p0.x()) * d.y() - (c.y() - p0.y()) * d.x()) / len;
        };
        // The curve never leaves 3/4 of the control polygon height.
        if (depth >= 12 || 0.75 * qMax(dist(c1), dist(c2)) <= r.chordToleranceMm) {
            pts.append(p3);
            return;
        }
        const QPointF a = (p0 + c1) / 2, b = (c1 + c2) / 2, c = (c2 + p3) / 2, ab = (a + b) / 2, bc = (b + c) / 2, m = (ab + bc) / 2;
        flatten(pts, p0, a, ab, m, depth + 1);
        flatten(pts, m, bc, c, p3, depth + 1);
    }

    static QRectF bounds(const QList<QPointF> &pts)
    {
        double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
        for (const QPointF &p : pts) {
            x0 = qMin(x0, p.x()); y0 = qMin(y0, p.y());
            x1 = qMax(x1, p.x()); y1 = qMax(y1, p.y());
        }
        return pts.isEmpty() ? QRectF() : QRectF(x0, y0, x1 - x0, y1 - y0);
    }

    void applyClip(const QList<SubPath> &path, bool evenOdd)
    {
        if (path.isEmpty()) return;
        QList<QPointF> all;
        for (const SubPath &s : path) all += s.pts;
        const QRectF b = bounds(all);
        bool rect = path.size() == 1 && all.size() >= 4;
        for (const QPointF &p : all) {
            rect = rect && (qAbs(p.x() - b.left()) < 0.01 || qAbs(p.x() - b.right()) < 0.01) &&
                   (qAbs(p.y() - b.top()) < 0.01 || qAbs(p.y() - b.bottom()) < 0.01);
        }
        const double x0 = qMax(gs.clip.left(), b.left()), y0 = qMax(gs.clip.top(), b.top());
        const double x1 = qMin(gs.clip.right(), b.right()), y1 = qMin(gs.clip.bottom(), b.bottom());
        gs.clip = QRectF(x0, y0, qMax(0.0, x1 - x0), qMax(0.0, y1 - y0));
        if (rect) return;
        auto area = std::make_shared<ClipArea>();
        for (const SubPath &s : path) if (s.pts.size() > 2) area->rings.append(s.pts);
        area->evenOdd = evenOdd;
        area->box = b;
        if (!area->rings.isEmpty()) gs.clipAreas.append(area);
    }

    /// Cuts a chain of segments with the clips that are not upright rectangles.
    QList<QList<QPointF>> insideAreas(const QList<QPointF> &pts) const
    {
        QList<QList<QPointF>> chains{pts};
        for (const auto &area : gs.clipAreas) {
            QList<QList<QPointF>> kept;
            for (const QList<QPointF> &c : std::as_const(chains)) {
                QList<QPointF> piece;
                const auto close = [&]() { if (piece.size() > 1) kept.append(piece); piece.clear(); };
                for (qsizetype i = 0; i + 1 < c.size(); ++i) {
                    const QPointF a = c.at(i), d = c.at(i + 1) - a;
                    QList<double> cuts{0.0, 1.0};
                    for (const QList<QPointF> &r : area->rings) {
                        for (qsizetype k = 0, j = r.size() - 1; k < r.size(); j = k++) {
                            const QPointF p = r.at(j), e = r.at(k) - p;
                            const double det = d.x() * e.y() - d.y() * e.x();
                            if (qAbs(det) < 1e-12) continue;
                            const QPointF ap = p - a;
                            const double t = (ap.x() * e.y() - ap.y() * e.x()) / det, u = (ap.x() * d.y() - ap.y() * d.x()) / det;
                            if (t > 0.0 && t < 1.0 && u >= 0.0 && u <= 1.0) cuts.append(t);
                        }
                    }
                    std::sort(cuts.begin(), cuts.end());
                    for (qsizetype k = 0; k + 1 < cuts.size(); ++k) {
                        if (cuts.at(k + 1) - cuts.at(k) < 1e-9) continue;
                        if (!area->contains(a + d * ((cuts.at(k) + cuts.at(k + 1)) / 2))) { close(); continue; }
                        if (piece.isEmpty()) piece.append(a + d * cuts.at(k));
                        const QPointF end = a + d * cuts.at(k + 1);
                        if (k > 0 && piece.size() > 1 && cuts.at(k) > 0.0) piece.last() = end; else piece.append(end);
                    }
                }
                close();
            }
            chains = kept;
        }
        return chains;
    }

    /// A circle or an arc drawn with Bezier curves only.
    bool emitRound(const SubPath &s, bool fillOnly)
    {
        const QList<QPointF> &p = s.pts;
        if (!s.onlyCurves || s.curves < 1 || p.size() < 6) return false;
        // Ends and middles of Bezier curves lie on the circle they stand for, other points only near it.
        const QList<int> &k = s.knots;
        const bool few = k.size() < 3;
        const QPointF a = p.first(), b = few ? p.at(k.first() / 2) : p.at(k.at(k.size() / 3 - (k.size() % 3 == 0))),
                      c = few ? p.at(k.first()) : p.at(k.at(2 * k.size() / 3 - (k.size() % 3 == 0)));
        const double det = 2.0 * (a.x() * (b.y() - c.y()) + b.x() * (c.y() - a.y()) + c.x() * (a.y() - b.y()));
        if (qAbs(det) < 1e-9) return false;
        const auto sq = [](QPointF q) { return q.x() * q.x() + q.y() * q.y(); };
        const QPointF m((sq(a) * (b.y() - c.y()) + sq(b) * (c.y() - a.y()) + sq(c) * (a.y() - b.y())) / det,
                        (sq(a) * (c.x() - b.x()) + sq(b) * (a.x() - c.x()) + sq(c) * (b.x() - a.x())) / det);
        const double rad = std::hypot(a.x() - m.x(), a.y() - m.y());
        const double tol = qMax(0.02, 0.0008 * rad);
        if (rad < 0.1 || rad > 20000.0) return false;
        double sweep = 0.0, prev = std::atan2(a.y() - m.y(), a.x() - m.x());
        const double start = prev;
        for (const QPointF &q : p) {
            if (qAbs(std::hypot(q.x() - m.x(), q.y() - m.y()) - rad) > tol) return false;
            const double ang = std::atan2(q.y() - m.y(), q.x() - m.x());
            const double step = std::remainder(ang - prev, 2.0 * kPi);
            if (sweep * step < -1e-9) return false; // turns back
            sweep += step;
            prev = ang;
        }
        const bool full = qAbs(sweep) > 2.0 * kPi - 0.01 && std::hypot(p.last().x() - a.x(), p.last().y() - a.y()) < tol;
        if (!full && (s.closed || fillOnly || qAbs(sweep) < 0.02 || qAbs(sweep) >= 2.0 * kPi)) return false;
        if (o.entities.size() >= kMaxEntities) { truncated = true; return true; }
        AiPdfVectorEntity e = styled(fillOnly);
        e.kind = full ? AiPdfVectorEntity::Kind::Circle : AiPdfVectorEntity::Kind::Arc;
        e.points = {m * r.drawingScale};
        e.radius = rad * r.drawingScale;
        const auto deg = [](double x) { x = std::fmod(qRadiansToDegrees(x), 360.0); x = x < 0.0 ? x + 360.0 : x; return x > 359.999 ? 0.0 : x; };
        e.startDeg = full ? 0.0 : deg(sweep > 0.0 ? start : start + sweep);
        e.endDeg = full ? 360.0 : deg(sweep > 0.0 ? start + sweep : start);
        o.entities.append(e);
        return true;
    }

    AiPdfVectorEntity styled(bool fillOnly) const
    {
        AiPdfVectorEntity e;
        e.filled = fillOnly;
        e.lineWidthMm = fillOnly ? 0.0 : gs.lineWidth * std::sqrt(qAbs(gs.ctm.determinant()));
        e.dashed = !fillOnly && gs.dashed;
        e.color = fillOnly ? gs.fill.color : gs.stroke.color;
        e.sourceLayer = layer;
        return e;
    }

    bool clipSegment(QPointF &p, QPointF &q) const
    {
        const double eps = 0.01;
        double t0 = 0.0, t1 = 1.0;
        const double dx = q.x() - p.x(), dy = q.y() - p.y();
        const double pp[4] = {-dx, dx, -dy, dy};
        const double qq[4] = {p.x() - gs.clip.left() + eps, gs.clip.right() + eps - p.x(),
                              p.y() - gs.clip.top() + eps, gs.clip.bottom() + eps - p.y()};
        for (int i = 0; i < 4; ++i) {
            if (qAbs(pp[i]) < 1e-12) { if (qq[i] < 0) return false; continue; }
            const double t = qq[i] / pp[i];
            if (pp[i] < 0) t0 = qMax(t0, t); else t1 = qMin(t1, t);
        }
        if (t0 > t1) return false;
        const QPointF a = p;
        if (t1 < 1.0) q = QPointF(a.x() + t1 * dx, a.y() + t1 * dy);
        if (t0 > 0.0) p = QPointF(a.x() + t0 * dx, a.y() + t0 * dy);
        return true;
    }

    void emitPath(QList<QPointF> pts, bool closed, bool fillOnly)
    {
        QList<QPointF> clean;
        for (const QPointF &p : pts) {
            if (clean.isEmpty() || std::hypot(p.x() - clean.last().x(), p.y() - clean.last().y()) > 1e-6) clean.append(p);
        }
        if (clean.size() > 2 && std::hypot(clean.first().x() - clean.last().x(), clean.first().y() - clean.last().y()) <= 1e-4) {
            clean.removeLast();
            closed = true;
        }
        if (clean.size() < 2) return;
        if (o.entities.size() >= kMaxEntities) { truncated = true; return; }
        AiPdfVectorEntity e = styled(fillOnly);
        e.kind = clean.size() == 2 ? AiPdfVectorEntity::Kind::Line : AiPdfVectorEntity::Kind::Polyline;
        e.closed = closed && clean.size() > 2;
        for (const QPointF &p : clean) e.points.append(p * r.drawingScale);
        o.entities.append(e);
    }

    void paintPath(const QList<SubPath> &path, bool stroke, bool fill)
    {
        if (path.isEmpty() || hidden) return;
        // A white fill hides what lies below it on paper; as geometry it would be a phantom outline.
        if (!stroke && fill && (gs.fill.color & 0xFFFFFF) == 0xFFFFFF) { ++o.whiteFillsSkipped; return; }
        ++o.vectorPathsCount;
        o.fillsCount += fill;
        o.whiteInkCount += stroke && (gs.stroke.color & 0xFFFFFF) == 0xFFFFFF;
        for (const SubPath &s : path) {
            QList<QPointF> pts = s.pts;
            const bool closed = s.closed || !stroke;
            const QRectF b = bounds(pts);
            if (b.right() < gs.clip.left() - 0.01 || b.left() > gs.clip.right() + 0.01 ||
                b.bottom() < gs.clip.top() - 0.01 || b.top() > gs.clip.bottom() + 0.01) continue;
            const bool inside = b.left() >= gs.clip.left() - 0.01 && b.right() <= gs.clip.right() + 0.01 &&
                                b.top() >= gs.clip.top() - 0.01 && b.bottom() <= gs.clip.bottom() + 0.01;
            bool cut = !inside;
            for (const auto &area : gs.clipAreas) {
                if (!cut && !area->box.isEmpty()) {
                    QList<QPointF> ring = pts;
                    if (closed) ring.append(pts.first());
                    const QList<QList<QPointF>> parts = insideAreas(ring);
                    cut = parts.size() != 1 || parts.first() != ring;
                    break;
                }
            }
            if (!cut) {
                if (!emitRound(s, !stroke)) emitPath(pts, closed, !stroke);
                continue;
            }
            if (closed) pts.append(pts.first());
            const auto emitPiece = [&](const QList<QPointF> &chain) {
                if (chain.size() < 2) return;
                if (gs.clipAreas.isEmpty()) { emitPath(chain, false, !stroke); return; }
                const QList<QList<QPointF>> parts = insideAreas(chain);
                for (const QList<QPointF> &part : parts) emitPath(part, false, !stroke);
            };
            QList<QPointF> piece;
            for (int i = 0; i + 1 < pts.size(); ++i) {
                QPointF p = pts.at(i), q = pts.at(i + 1);
                const QPointF q0 = q;
                if (!clipSegment(p, q)) { emitPiece(piece); piece.clear(); continue; }
                if (piece.isEmpty() || p != pts.at(i)) { emitPiece(piece); piece = {p}; }
                piece.append(q);
                if (q != q0) { emitPiece(piece); piece.clear(); }
            }
            emitPiece(piece);
        }
    }

    void showText(const QByteArray &s, QTransform &tm)
    {
        if (!gs.font) return;
        const int step = gs.font->composite ? 2 : 1;
        for (int i = 0; i + step <= s.size(); i += step) {
            const int code = codeOf(s.mid(i, step));
            const double w = gs.font->widths.value(code, gs.font->defaultWidth) * gs.font->widthScale;
            const QTransform full = QTransform(gs.fontSize * gs.hScale, 0, 0, gs.fontSize, 0, gs.rise) * tm * gs.ctm;
            const QPointF a = full.map(QPointF(0, 0)), b = full.map(QPointF(w, 0)), up = full.map(QPointF(0, 1));
            const QString u = gs.font->toUnicode.value(code);
            if (gs.renderMode != 3 && gs.renderMode != 7 && !hidden) {
                const QPointF one = full.map(QPointF(1, 0));
                const double em = std::hypot(up.x() - a.x(), up.y() - a.y());
                if (u.isEmpty() || u.at(0).unicode() == 0xFFFD) ++undecodable;
                else if (!u.trimmed().isEmpty()) glyph(a, b, em, em > 0.0 ? std::hypot(one.x() - a.x(), one.y() - a.y()) / em : 1.0, u);
            }
            double adv = w * gs.fontSize + gs.charSpace;
            if (step == 1 && code == 32) adv += gs.wordSpace;
            tm = QTransform(1, 0, 0, 1, adv * gs.hScale, 0) * tm;
        }
    }

    /// Glyphs arrive one by one from many producers; joins them along the baseline.
    void glyph(QPointF a, QPointF b, double em, double factor, const QString &u)
    {
        if (!gs.clip.adjusted(-em, -em, em, em).contains(a)) return;
        for (const auto &area : gs.clipAreas) {
            if (!area->contains((a + b) / 2) && !area->contains(a) && !area->contains(b)) return;
        }
        ++visibleGlyphs;
        const double ang = std::atan2(b.y() - a.y(), b.x() - a.x());
        if (mHasRun && qAbs(em - mRun.em) < 0.03 * em && qAbs(factor - mRun.widthFactor) < 0.03 * factor && mRun.color == gs.fill.color &&
            qAbs(std::remainder(ang - mRun.angle, 2 * kPi)) < 0.01) {
            const double cx = std::cos(ang), cy = std::sin(ang);
            const QPointF d = a - mRun.end;
            const double along = d.x() * cx + d.y() * cy, across = qAbs(-d.x() * cy + d.y() * cx);
            if (across < 0.15 * em && along > -0.4 * em * factor && along < em * factor) {
                if (along > 0.18 * em * factor) mRun.text += QLatin1Char(' ');
                mRun.text += u;
                mRun.end = b;
                return;
            }
        }
        flushText();
        mRun = TextRun{a, b, ang, em, factor, u, layer, gs.fill.color};
        mHasRun = true;
    }

    void flushText()
    {
        if (mHasRun) runs.append(mRun);
        mHasRun = false;
    }

    static constexpr double kPi = 3.14159265358979323846;
    PdfFile &f;
    const AiPdfVectorRequest &r;
    AiPdfVectorPage &o;
    GState gs;
    QString layer;
    bool hidden = false;
    QSet<int> hiddenGroups;
    QHash<QByteArray, std::shared_ptr<PdfFont>> mFonts;
    TextRun mRun;
    bool mHasRun = false;
};

// ── DXF ─────────────────────────────────────────────────────────────────────
const QList<QPair<int, QRgb>> &aciPalette()
{
    static const QList<QPair<int, QRgb>> palette = [] {
        QList<QPair<int, QRgb>> p = {
            {1, qRgb(255, 0, 0)}, {2, qRgb(255, 255, 0)}, {3, qRgb(0, 255, 0)}, {4, qRgb(0, 255, 255)},
            {5, qRgb(0, 0, 255)}, {6, qRgb(255, 0, 255)}, {7, qRgb(0, 0, 0)}, {7, qRgb(255, 255, 255)},
            {8, qRgb(128, 128, 128)}, {9, qRgb(192, 192, 192)}, {250, qRgb(51, 51, 51)}, {251, qRgb(80, 80, 80)},
            {252, qRgb(105, 105, 105)}, {253, qRgb(130, 130, 130)}, {254, qRgb(190, 190, 190)}};
        const double level[5] = {1.0, 0.74, 0.506, 0.408, 0.31};
        for (int i = 10; i < 250; ++i) {
            p.append({i, QColor::fromHsvF(float((i / 10 - 1) * 15 / 360.0), i % 2 ? 0.5f : 1.0f, float(level[(i % 10) / 2])).rgb()});
        }
        return p;
    }();
    return palette;
}

QRgb aciColor(int index)
{
    for (const auto &e : aciPalette()) if (e.first == index) return e.second;
    return 0xFF000000;
}

int nearestAci(QRgb c)
{
    c |= 0xFF000000;
    thread_local QHash<QRgb, int> local;
    const auto it = local.constFind(c);
    if (it != local.constEnd()) return *it;
    int best = 7;
    long bestD = LONG_MAX;
    for (const auto &e : aciPalette()) {
        const long dr = qRed(c) - qRed(e.second), dg = qGreen(c) - qGreen(e.second), db = qBlue(c) - qBlue(e.second);
        const long d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
        if (d < bestD) { bestD = d; best = e.first; }
    }
    local.insert(c, best);
    return best;
}

int lineweightCode(double mm)
{
    static const int codes[] = {0, 5, 9, 13, 15, 18, 20, 25, 30, 35, 40, 50, 53, 60, 70, 80, 90, 100, 106, 120, 140, 158, 200, 211};
    int best = 0;
    for (int c : codes) {
        if (qAbs(c - mm * 100.0) < qAbs(best - mm * 100.0)) best = c;
    }
    return best;
}

/// R2000 stores text in the drawing code page, so anything beyond ASCII uses \U+XXXX.
QByteArray dxfString(const QString &s)
{
    QString clean;
    for (const QChar ch : s) {
        if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) clean += QLatin1Char(' ');
        else if (ch.unicode() >= 32 && ch.unicode() != 127) clean += ch;
    }
    return clean.toUtf8();
}

QString cleanLayerName(QString s)
{
    static const QRegularExpression bad(QStringLiteral("[<>/\\\\\":;?*|=`,\\x00-\\x1F]"));
    s.replace(bad, QStringLiteral("_"));
    return s.trimmed().left(120);
}

QByteArray num(double v)
{
    if (qAbs(v) < 5e-9) v = 0.0;
    return QByteArray::number(v, 'f', 8);
}

class DxfWriter
{
public:
    QByteArray write(const AiPdfVectorPage &page)
    {
        QStringList layers{QStringLiteral("0")};
        for (const AiPdfVectorEntity &e : page.entities) {
            if (!seen.contains(e.layer)) { seen.insert(e.layer); layers.append(e.layer); }
        }
        // R2000 text depends on a code page; R2007 is the first version with UTF-8 text.
        bool ascii = true;
        for (const AiPdfVectorEntity &e : page.entities) {
            for (const QChar ch : QString(e.text + e.layer)) ascii = ascii && ch.unicode() < 127;
        }
        // True colour needs R2004 or later: used when a colour is not one of the 255 indexed ones.
        for (const AiPdfVectorEntity &e : page.entities) ascii = ascii && exactAci(e.color);
        modern = !ascii;
        const QRectF x = page.modelExtents;
        g(0, "SECTION"); g(2, "HEADER");
        g(9, "$ACADVER"); g(1, ascii ? "AC1015" : "AC1021");
        g(9, "$DWGCODEPAGE"); g(3, "ANSI_1252");
        g(9, "$INSBASE"); pt(10, QPointF(0, 0));
        g(9, "$EXTMIN"); pt(10, x.topLeft());
        g(9, "$EXTMAX"); pt(10, x.bottomRight());
        g(9, "$INSUNITS"); g(70, "4");
        g(9, "$MEASUREMENT"); g(70, "1");
        g(9, "$LTSCALE"); g(40, num(page.drawingScale));
        g(9, "$HANDSEED"); g(5, "FFFFFFF");
        g(0, "ENDSEC");
        g(0, "SECTION"); g(2, "CLASSES"); g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "TABLES");
        table("VPORT", "8", 1);
        record("VPORT", "8", "AcDbViewportTableRecord", "*Active");
        g(70, "0"); g(10, "0.0"); g(20, "0.0"); g(11, "1.0"); g(21, "1.0");
        g(12, num(x.center().x())); g(22, num(x.center().y()));
        g(13, "0.0"); g(23, "0.0"); g(14, "10.0"); g(24, "10.0"); g(15, "10.0"); g(25, "10.0");
        g(16, "0.0"); g(26, "0.0"); g(36, "1.0"); g(17, "0.0"); g(27, "0.0"); g(37, "0.0");
        g(40, num(qMax(1.0, x.height() * 1.1))); g(41, "1.5"); g(42, "50.0"); g(43, "0.0"); g(44, "0.0"); g(50, "0.0"); g(51, "0.0");
        g(71, "0"); g(72, "100"); g(73, "1"); g(74, "3"); g(75, "0"); g(76, "0"); g(77, "0"); g(78, "0");
        g(0, "ENDTAB");
        table("LTYPE", "5", 4);
        for (const char *n : {"ByBlock", "ByLayer", "Continuous"}) {
            record("LTYPE", "5", "AcDbLinetypeTableRecord", n);
            g(70, "0"); g(3, ""); g(72, "65"); g(73, "0"); g(40, "0.0");
        }
        record("LTYPE", "5", "AcDbLinetypeTableRecord", "DASHED");
        g(70, "0"); g(3, "Dashed __ __ __"); g(72, "65"); g(73, "2"); g(40, "4.5");
        g(49, "3.0"); g(74, "0"); g(49, "-1.5"); g(74, "0");
        g(0, "ENDTAB");
        table("LAYER", "2", layers.size());
        for (const QString &l : layers) {
            record("LAYER", "2", "AcDbLayerTableRecord", dxfString(l));
            g(70, "0"); g(62, "7"); g(6, l == QLatin1String("PDF_DASHED") ? "DASHED" : "Continuous"); g(370, "-3"); g(390, "F");
        }
        g(0, "ENDTAB");
        table("STYLE", "3", 1);
        record("STYLE", "3", "AcDbTextStyleTableRecord", "Standard");
        g(70, "0"); g(40, "0.0"); g(41, "1.0"); g(50, "0.0"); g(71, "0"); g(42, "2.5"); g(3, "arial.ttf"); g(4, "");
        g(0, "ENDTAB");
        table("VIEW", "6", 0); g(0, "ENDTAB");
        table("UCS", "7", 0); g(0, "ENDTAB");
        table("APPID", "9", 1);
        record("APPID", "9", "AcDbRegAppTableRecord", "ACAD");
        g(70, "0");
        g(0, "ENDTAB");
        g(0, "TABLE"); g(2, "DIMSTYLE"); g(5, "A"); g(330, "0"); g(100, "AcDbSymbolTable"); g(70, "0"); g(100, "AcDbDimStyleTable");
        g(0, "ENDTAB");
        table("BLOCK_RECORD", "1", 2);
        blockRecord("1F", "*Model_Space");
        blockRecord("1B", "*Paper_Space");
        g(0, "ENDTAB");
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "BLOCKS");
        block("1F", "*Model_Space", false);
        block("1B", "*Paper_Space", true);
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "ENTITIES");
        for (const AiPdfVectorEntity &e : page.entities) entity(e);
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "OBJECTS");
        g(0, "DICTIONARY"); g(5, "C"); g(330, "0"); g(100, "AcDbDictionary"); g(281, "1");
        g(3, "ACAD_GROUP"); g(350, "D"); g(3, "ACAD_PLOTSTYLENAME"); g(350, "E");
        g(0, "DICTIONARY"); g(5, "D"); g(330, "C"); g(100, "AcDbDictionary"); g(281, "1");
        g(0, "ACDBDICTIONARYWDFLT"); g(5, "E"); g(330, "C"); g(100, "AcDbDictionary"); g(281, "1");
        g(3, "Normal"); g(350, "F"); g(100, "AcDbDictionaryWithDefault"); g(340, "F");
        g(0, "ACDBPLACEHOLDER"); g(5, "F"); g(330, "E");
        g(0, "ENDSEC");
        g(0, "EOF");
        return out;
    }

private:
    void g(int code, const QByteArray &v) { out += QByteArray::number(code).rightJustified(3, ' ') + "\r\n" + v + "\r\n"; }
    void pt(int code, QPointF p) { g(code, num(p.x())); g(code + 10, num(p.y())); g(code + 20, "0.0"); }
    QByteArray handle() { return QByteArray::number(next++, 16).toUpper(); }
    void table(const char *name, const char *h, qsizetype count)
    {
        g(0, "TABLE"); g(2, name); g(5, h); g(330, "0"); g(100, "AcDbSymbolTable"); g(70, QByteArray::number(count));
    }
    void record(const char *type, const char *owner, const char *sub, const QByteArray &name)
    {
        g(0, type); g(5, handle()); g(330, owner); g(100, "AcDbSymbolTableRecord"); g(100, sub); g(2, name);
    }
    void blockRecord(const char *h, const char *name)
    {
        g(0, "BLOCK_RECORD"); g(5, h); g(330, "1"); g(100, "AcDbSymbolTableRecord"); g(100, "AcDbBlockTableRecord"); g(2, name); g(340, "0");
    }
    void block(const char *owner, const char *name, bool paper)
    {
        g(0, "BLOCK"); g(5, handle()); g(330, owner); g(100, "AcDbEntity");
        if (paper) g(67, "1");
        g(8, "0"); g(100, "AcDbBlockBegin"); g(2, name); g(70, "0"); g(10, "0.0"); g(20, "0.0"); g(30, "0.0"); g(3, name); g(1, "");
        g(0, "ENDBLK"); g(5, handle()); g(330, owner); g(100, "AcDbEntity");
        if (paper) g(67, "1");
        g(8, "0"); g(100, "AcDbBlockEnd");
    }
    void head(const char *type, const AiPdfVectorEntity &e)
    {
        g(0, type); g(5, handle()); g(330, "1F"); g(100, "AcDbEntity"); g(8, dxfString(e.layer));
        if (e.dashed) g(6, "DASHED");
        const bool white = (e.color & 0xFFFFFF) == 0xFFFFFF;
        g(62, white ? QByteArray("255") : QByteArray::number(nearestAci(e.color)));
        if (modern && !exactAci(e.color)) g(420, QByteArray::number(int(e.color & 0xFFFFFF)));
        if (e.kind != AiPdfVectorEntity::Kind::Text) g(370, QByteArray::number(lineweightCode(e.lineWidthMm)));
    }
    void entity(const AiPdfVectorEntity &e)
    {
        switch (e.kind) {
        case AiPdfVectorEntity::Kind::Line:
            head("LINE", e);
            g(100, "AcDbLine"); pt(10, e.points.at(0)); pt(11, e.points.at(1));
            break;
        case AiPdfVectorEntity::Kind::Polyline:
            head("LWPOLYLINE", e);
            g(100, "AcDbPolyline"); g(90, QByteArray::number(e.points.size())); g(70, e.closed ? "1" : "0");
            for (const QPointF &p : e.points) { g(10, num(p.x())); g(20, num(p.y())); }
            break;
        case AiPdfVectorEntity::Kind::Text:
            head("TEXT", e);
            g(100, "AcDbText"); pt(10, e.points.at(0)); g(40, num(e.textHeight)); g(1, dxfString(e.text));
            g(50, num(e.rotationDeg));
            if (qAbs(e.widthFactor - 1.0) > 0.01) g(41, num(qBound(0.05, e.widthFactor, 20.0)));
            g(7, "Standard"); g(100, "AcDbText");
            break;
        case AiPdfVectorEntity::Kind::Circle:
        case AiPdfVectorEntity::Kind::Arc: {
            const bool arc = e.kind == AiPdfVectorEntity::Kind::Arc;
            head(arc ? "ARC" : "CIRCLE", e);
            g(100, "AcDbCircle"); pt(10, e.points.at(0)); g(40, num(e.radius));
            if (arc) { g(100, "AcDbArc"); g(50, num(e.startDeg)); g(51, num(e.endDeg)); }
            break;
        }
        }
    }

    static bool exactAci(QRgb c)
    {
        const int i = nearestAci(c);
        return (c & 0xFFFFFF) == 0xFFFFFF || (c & 0xFFFFFF) == 0 || aciColor(i) == (c | 0xFF000000);
    }

    QByteArray out;
    bool modern = false;
    QSet<QString> seen;
    quint32 next = 0x100;
};

/// A font used by the page whose codes do not say which characters they stand for.
bool hasUnmappedFont(PdfFile &file, const PdfObj &res, QSet<int> &seen, int depth)
{
    if (depth > 6) return false;
    const PdfObj fonts = file.get(res, "Font");
    for (const PdfObj &ref : fonts.dict) {
        if (ref.type == PdfObj::Ref) {
            if (seen.contains(int(ref.num))) continue;
            seen.insert(int(ref.num));
        }
        const PdfObj fd = file.resolve(ref);
        if (file.get(fd, "ToUnicode").type == PdfObj::Stream) continue;
        if (file.get(fd, "Subtype").isName("Type0")) {
            const PdfObj desc = file.get(fd, "DescendantFonts");
            const PdfObj info = file.get(desc.array.isEmpty() ? PdfObj() : file.resolve(desc.array.first()), "CIDSystemInfo");
            const QByteArray order = file.get(info, "Ordering").bytes; // Asian collections have public tables
            if (order.isEmpty() || order == "Identity" || order == "UCS") return true;
            continue;
        }
        const PdfObj diff = file.get(file.get(fd, "Encoding"), "Differences");
        int unknown = 0, named = 0;
        for (const PdfObj &d : diff.array) {
            if (d.type != PdfObj::Name) continue;
            ++named;
            // Real glyph names are letters; g12, C0034, a7 or glyph5 are numbers given by a subsetter.
            static const QRegularExpression numbered(QStringLiteral("^(?:[a-zA-Z]{1,2}|glyph|cid|index)[_.]?\\d+$"));
            unknown += glyphNameToUnicode(d.bytes).isEmpty() && numbered.match(QString::fromLatin1(d.bytes)).hasMatch();
        }
        if (unknown > 0 && unknown * 2 >= named) return true;
    }
    const PdfObj forms = file.get(res, "XObject");
    for (const PdfObj &ref : forms.dict) {
        if (ref.type != PdfObj::Ref || seen.contains(int(ref.num))) continue;
        seen.insert(int(ref.num));
        const PdfObj own = file.get(file.resolve(ref), "Resources");
        if (own.hasDict() && hasUnmappedFont(file, own, seen, depth + 1)) return true;
    }
    return false;
}

QTransform pageToMm(const AiPdfPageGeometry &g, QSizeF &sizeOut)
{
    const double k = kMmPerPt * g.userUnit;
    const double w = g.box.width() * k, h = g.box.height() * k;
    // User space -> millimetres with the origin in the lower left corner of the unrotated page.
    const QTransform base(k, 0, 0, k, -g.box.left() * k, -g.box.top() * k);
    switch (g.rotationDegrees) {
    case 90:
        sizeOut = QSizeF(h, w);
        return base * QTransform(0, -1, 1, 0, 0, w);
    case 180:
        sizeOut = QSizeF(w, h);
        return base * QTransform(-1, 0, 0, -1, w, h);
    case 270:
        sizeOut = QSizeF(h, w);
        return base * QTransform(0, 1, -1, 0, h, 0);
    default:
        sizeOut = QSizeF(w, h);
        return base;
    }
}

QString layerFor(const AiPdfVectorEntity &e, const QString &mode)
{
    if (mode == QLatin1String("source") && !e.sourceLayer.isEmpty()) {
        const QString s = cleanLayerName(e.sourceLayer);
        if (!s.isEmpty()) return s;
    }
    if ((e.color & 0xFFFFFF) == 0xFFFFFF) return QStringLiteral("PDF_WHITE");
    if (e.kind == AiPdfVectorEntity::Kind::Text) return QStringLiteral("PDF_TEXT");
    if (mode == QLatin1String("color")) {
        return QStringLiteral("PDF_COLOR_%1").arg(e.color & 0xFFFFFF, 6, 16, QLatin1Char('0')).toUpper();
    }
    if (e.filled) return QStringLiteral("PDF_HATCH_FILL");
    if (e.dashed) return QStringLiteral("PDF_DASHED");
    return e.lineWidthMm >= 0.45 ? QStringLiteral("PDF_THICK") : QStringLiteral("PDF_LINES");
}

} // namespace

QJsonObject AiPdfVectorPage::statsJson() const
{
    int lines = 0, polylines = 0, texts = 0, circles = 0, arcs = 0;
    qint64 segments = 0;
    QMap<QString, int> layers;
    if (rasterVectorized) {
        lines = rasterVectorization.lines.size();
        polylines = rasterVectorization.polylines.size();
        circles = rasterVectorization.circles.size();
        arcs = rasterVectorization.arcs.size();
        texts = rasterVectorization.texts.size();
        segments = lines;
        for (const auto &l : rasterVectorization.lines) ++layers[l.layer];
        for (const auto &pl : rasterVectorization.polylines) {
            ++layers[pl.layer];
            segments += qMax<qsizetype>(0, pl.points.size() - (pl.closed ? 0 : 1));
        }
        for (const auto &c : rasterVectorization.circles) ++layers[c.layer];
        for (const auto &a : rasterVectorization.arcs) ++layers[a.layer];
        for (const auto &t : rasterVectorization.texts) ++layers[t.layer];
    } else {
        for (const AiPdfVectorEntity &e : entities) {
            ++layers[e.layer];
            switch (e.kind) {
            case AiPdfVectorEntity::Kind::Line: ++lines; ++segments; break;
            case AiPdfVectorEntity::Kind::Polyline: ++polylines; segments += e.points.size() - (e.closed ? 0 : 1); break;
            case AiPdfVectorEntity::Kind::Text: ++texts; break;
            case AiPdfVectorEntity::Kind::Circle: ++circles; break;
            case AiPdfVectorEntity::Kind::Arc: ++arcs; break;
            }
        }
    }
    QJsonObject layerObj;
    for (auto it = layers.constBegin(); it != layers.constEnd(); ++it) layerObj.insert(it.key(), it.value());
    QJsonObject obj{
        {QStringLiteral("page"), pageNumber},
        {QStringLiteral("page_size_mm"), QJsonArray{pageMm.width(), pageMm.height()}},
        {QStringLiteral("rotation_degrees"), rotationDegrees},
        {QStringLiteral("drawing_scale"), drawingScale},
        {QStringLiteral("units"), QStringLiteral("mm")},
        {QStringLiteral("vector_paths_count"), vectorPathsCount},
        {QStringLiteral("raster_images_count"), rasterImagesCount},
        {QStringLiteral("is_raster_only_scan"), isRasterOnlyScan},
        {QStringLiteral("raster_vectorized"), rasterVectorized},
        {QStringLiteral("segments_count"), segments},
        {QStringLiteral("lines_count"), lines},
        {QStringLiteral("polylines_count"), polylines},
        {QStringLiteral("circles_count"), circles},
        {QStringLiteral("arcs_count"), arcs},
        {QStringLiteral("texts_count"), texts},
        {QStringLiteral("curves_flattened"), curvesFlattened},
        {QStringLiteral("white_fills_skipped"), whiteFillsSkipped},
        {QStringLiteral("white_ink_count"), whiteInkCount},
        {QStringLiteral("fills_as_outlines"), fillsCount},
        {QStringLiteral("annotations_drawn"), annotationsDrawn},
        {QStringLiteral("hidden_layers_skipped"), QJsonArray::fromStringList(hiddenLayers)},
        {QStringLiteral("text_source"), textSource},
        {QStringLiteral("layers"), layerObj},
        {QStringLiteral("model_extents_mm"), QJsonArray{modelExtents.left(), modelExtents.top(), modelExtents.right(), modelExtents.bottom()}},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
    if (rasterVectorized) {
        obj.insert(QStringLiteral("raster_vectorization"), rasterVectorization.statsJson());
    }
    return obj;
}

bool AiPdfVectorExtractor::parseDrawingScale(const QString &text, double &scaleOut)
{
    static const QRegularExpression re(QStringLiteral("^\\s*(?:[MМ]\\s*)?(\\d+(?:[.,]\\d+)?)(?:\\s*[:/]\\s*(\\d+(?:[.,]\\d+)?))?\\s*$"),
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(text);
    if (!m.hasMatch()) return false;
    const double a = m.captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
    if (m.captured(2).isEmpty()) {
        scaleOut = a;
    } else {
        const double b = m.captured(2).replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
        if (a <= 0.0) return false;
        scaleOut = b / a;
    }
    return scaleOut > 0.0 && scaleOut <= 1e6;
}

QList<AiPdfPageGeometry> AiPdfVectorExtractor::readPageGeometry(const QString &pdfPath)
{
    QList<AiPdfPageGeometry> out;
    PdfFile file;
    QString err;
    if (!file.open(pdfPath, err)) return out;
    for (const PageNode &p : file.pages()) out.append(p.geometry);
    return out;
}

QList<AiPdfPageGeometry> AiPdfVectorExtractor::readPageGeometry(const QByteArray &pdfData)
{
    QList<AiPdfPageGeometry> out;
    PdfFile file;
    QString err;
    if (!file.openData(pdfData, QString(), err)) return out;
    for (const PageNode &p : file.pages()) out.append(p.geometry);
    return out;
}

QHash<int, AiPdfPageNotes> AiPdfVectorExtractor::readPageNotes(const QByteArray &pdfData, const QList<int> &pages0)
{
    QHash<int, AiPdfPageNotes> all;
    PdfFile file;
    QString err;
    if (!file.openData(pdfData, QString(), err)) return all;
    for (int index : pages0) {
        if (index < 0 || index >= file.pages().size() || AiToolCancellation::isCancelled()) continue;
        const PageNode &page = file.pages().at(index);
        AiPdfPageNotes out;
        QSizeF mm;
        const QTransform toMm = pageToMm(page.geometry, mm);
        const PdfObj annots = file.get(page.dict, "Annots");
        for (const PdfObj &ref : annots.array) {
            const PdfObj a = file.resolve(ref);
            const QByteArray sub = file.get(a, "Subtype").bytes;
            if (!a.hasDict() || (int(file.num(a, "F", 0)) & 2) || sub == "Popup" || sub == "Link") continue;
            AiPdfPageNotes::Note n;
            if (sub == "Widget") {
                n.kind = QStringLiteral("form_field");
                PdfObj node = a, value;
                QByteArray type;
                QStringList names;
                for (int i = 0; i < 32 && node.hasDict(); ++i) {
                    if (node.dict.contains("T")) names.prepend(pdfText(file.get(node, "T").bytes));
                    if (value.type == PdfObj::Null) value = file.get(node, "V");
                    if (type.isEmpty()) type = file.get(node, "FT").bytes;
                    node = file.get(node, "Parent");
                }
                n.title = names.join(QLatin1Char('.'));
                if (type == "Btn") {
                    const QByteArray state = file.get(a, "AS").bytes;
                    if (!state.isEmpty() && state != "Off") n.text = QStringLiteral("[x]");
                } else if (value.type == PdfObj::Str) {
                    n.text = pdfText(value.bytes);
                } else if (value.type == PdfObj::Stream) {
                    n.text = pdfText(file.decode(value));
                } else if (value.type == PdfObj::Array) {
                    QStringList picked;
                    for (const PdfObj &v : value.array) picked.append(pdfText(file.resolve(v).bytes));
                    n.text = picked.join(QStringLiteral(", "));
                }
            } else {
                n.kind = QString::fromLatin1(sub);
                n.title = pdfText(file.get(a, "T").bytes);
                n.text = pdfText(file.get(a, "Contents").bytes);
            }
            n.text = n.text.trimmed();
            if (n.text.isEmpty()) continue;
            const QList<PdfObj> rc = file.get(a, "Rect").array;
            if (rc.size() >= 4 && !mm.isEmpty()) {
                double v[4];
                for (int i = 0; i < 4; ++i) v[i] = file.resolve(rc.at(i)).num;
                const QRectF r = toMm.mapRect(QRectF(QPointF(v[0], v[1]), QPointF(v[2], v[3])).normalized());
                n.normalizedRect = QRectF(r.left() / mm.width(), 1.0 - r.bottom() / mm.height(), r.width() / mm.width(), r.height() / mm.height());
            }
            out.notes.append(n);
        }
        QSet<int> seen;
        if (hasUnmappedFont(file, page.resources, seen, 0)) {
            AiPdfVectorRequest req;
            AiPdfVectorPage ignored;
            ignored.pageMm = mm;
            Interpreter in(file, req, ignored);
            in.readHiddenLayers();
            in.run(page, toMm);
            out.unmappedGlyphs = in.undecodable;
            out.glyphs = in.undecodable + in.visibleGlyphs;
        }
        all.insert(index, out);
    }
    return all;
}

QSet<int> AiPdfVectorExtractor::pagesWithImages(const QString &pdfPath)
{
    QSet<int> out;
    PdfFile file;
    QString err;
    if (!file.open(pdfPath, err)) return out;
    const std::function<bool(const PdfObj &, QSet<int> &, int)> has = [&](const PdfObj &res, QSet<int> &seen, int depth) {
        const PdfObj forms = file.get(res, "XObject");
        for (const PdfObj &ref : forms.dict) {
            if (depth > 6 || ref.type != PdfObj::Ref || seen.contains(int(ref.num))) continue;
            seen.insert(int(ref.num));
            const PdfObj x = file.resolve(ref);
            if (file.get(x, "Subtype").isName("Image") || has(file.get(x, "Resources"), seen, depth + 1)) return true;
        }
        return false;
    };
    for (int i = 0; i < file.pages().size(); ++i) {
        const PageNode &page = file.pages().at(i);
        QSet<int> seen;
        bool image = has(page.resources, seen, 0);
        const PdfObj c = file.get(page.dict, "Contents");
        if (!image && c.type == PdfObj::Stream && c.bytes.size() > 0) {
            const QByteArray body = file.decode(c);
            image = body.contains("\nBI") && body.contains("ID"); // inline image
        }
        if (image) out.insert(i);
    }
    return out;
}

bool AiPdfVectorExtractor::isPageNumberCorner(const QString &corner)
{
    return corner == QLatin1String("top_left") || corner == QLatin1String("top_right") ||
           corner == QLatin1String("bottom_left") || corner == QLatin1String("bottom_right");
}

bool AiPdfVectorExtractor::stampPageNumbers(const QString &inPdf, const QString &outPdf,
                                            const AiPdfPageNumberOptions &options, QString *errOut)
{
    const auto fail = [errOut](const QString &msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    if (!isPageNumberCorner(options.corner)) {
        return fail(QStringLiteral("Неизвестный угол нумерации «%1»: допустимы top_left, top_right, bottom_left, bottom_right.")
                        .arg(options.corner));
    }
    PdfFile file;
    QString err;
    if (!file.open(inPdf, err)) return fail(err);
    if (file.damaged()) return fail(QStringLiteral("PDF повреждён: нумерация страниц не наносилась."));
    if (!file.hasClassicXref()) {
        return fail(QStringLiteral("PDF хранит таблицу объектов в потоке (PDF 1.5+): нумерация таких файлов не поддерживается."));
    }

    QByteArray out = file.data();
    if (!out.endsWith('\n')) out += '\n';
    QMap<int, QPair<qsizetype, QByteArray>> written; // object number -> offset, generation
    int nextId = file.nextFreeId();
    const auto put = [&](int id, const QByteArray &generation, const QByteArray &body) {
        written.insert(id, {out.size(), generation});
        out += QByteArray::number(id) + ' ' + generation + " obj\n" + body + "\nendobj\n";
    };
    const auto putStream = [&](const QByteArray &body) {
        const int id = nextId++;
        put(id, "0", "<< /Length " + QByteArray::number(body.size()) + " >>\nstream\n" + body + "\nendstream");
        return id;
    };
    const int fontId = nextId++;
    put(fontId, "0", "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
    const int openId = putStream("q");

    const bool right = options.corner.endsWith(QLatin1String("right"));
    const bool top = options.corner.startsWith(QLatin1String("top"));
    for (int i = qMax(0, options.firstNumberedPage - 1); i < file.pages().size(); ++i) {
        const PageNode &page = file.pages().at(i);
        if (page.ref.type != PdfObj::Ref || written.contains(int(page.ref.num))) {
            return fail(QStringLiteral("Страница %1 не имеет собственного объекта PDF: нумерация не наносилась.").arg(i + 1));
        }
        const QByteArray digits = QByteArray::number(i + 1);
        const double unit = 1.0 / (kMmPerPt * page.geometry.userUnit); // user space units in 1 mm
        const double size = options.digitHeightMm * unit / 0.718;      // Helvetica digit height
        const double width = digits.size() * 0.556 * size;
        const int rot = page.geometry.rotationDegrees;
        const QRectF box = page.geometry.box;
        const bool turned = rot == 90 || rot == 270;
        const double w = turned ? box.height() : box.width(), h = turned ? box.width() : box.height();
        // Baseline start on the displayed sheet, origin in its lower left corner.
        const double x = right ? w - options.insetXmm * unit - width : options.insetXmm * unit;
        const double y = top ? h - (options.insetYmm + options.digitHeightMm) * unit : options.insetYmm * unit;
        QList<double> m;
        if (rot == 90) m = {0, 1, -1, 0, box.right() - y, box.top() + x};
        else if (rot == 180) m = {-1, 0, 0, -1, box.right() - x, box.bottom() - y};
        else if (rot == 270) m = {0, -1, 1, 0, box.left() + y, box.bottom() - x};
        else m = {1, 0, 0, 1, box.left() + x, box.top() + y};
        QByteArray tm;
        for (double v : m) tm += pdfNumber(v) + ' ';
        const int textId = putStream("Q\nq /Artifact BMC BT 0 g 0 Tr /AiPageNo " + pdfNumber(size) + " Tf " + tm +
                                     "Tm (" + digits + ") Tj ET EMC Q");

        PdfObj dict = page.dict;
        PdfObj contents;
        contents.type = PdfObj::Array;
        contents.array.append(refTo(openId));
        const PdfObj original = dict.dict.value("Contents");
        const PdfObj resolved = file.resolve(original);
        if (resolved.type == PdfObj::Array) contents.array.append(resolved.array);
        else if (resolved.type == PdfObj::Stream) contents.array.append(original);
        contents.array.append(refTo(textId));
        dict.dict.insert("Contents", contents);

        PdfObj resources = page.resources;
        resources.type = PdfObj::Dict;
        PdfObj fonts = file.get(resources, "Font");
        fonts.type = PdfObj::Dict;
        fonts.dict.insert("AiPageNo", refTo(fontId));
        resources.dict.insert("Font", fonts);
        dict.dict.insert("Resources", resources);
        put(int(page.ref.num), page.ref.bytes.isEmpty() ? QByteArray("0") : page.ref.bytes, serialize(dict));
    }

    const qsizetype xref = out.size();
    out += "xref\n";
    for (auto it = written.constBegin(); it != written.constEnd(); ++it) {
        out += QByteArray::number(it.key()) + " 1\n" + QByteArray::number(it.value().first).rightJustified(10, '0') + ' ' +
               it.value().second.rightJustified(5, '0') + " n \n";
    }
    PdfObj trailer;
    trailer.type = PdfObj::Dict;
    for (const char *key : {"Root", "Info", "ID"}) {
        if (file.trailer().contains(key)) trailer.dict.insert(key, file.trailer().value(key));
    }
    PdfObj n;
    n.type = PdfObj::Num;
    n.num = nextId;
    trailer.dict.insert("Size", n);
    n.num = double(file.startXref());
    trailer.dict.insert("Prev", n);
    out += "trailer\n" + serialize(trailer) + "\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";

    QFile f(outPdf);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(out) != out.size()) {
        return fail(QStringLiteral("Не удалось записать PDF: %1").arg(outPdf));
    }
    return true;
}

bool AiPdfVectorExtractor::extractPage(const AiPdfVectorRequest &req, AiPdfVectorPage &out)
{
    out = AiPdfVectorPage{};
    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Извлечение векторной геометрии остановлено пользователем.");
        return false;
    }
    if (!(req.drawingScale > 0.0) || !(req.chordToleranceMm > 0.0)) {
        out.error = QStringLiteral("drawing_scale и допуск хорды должны быть больше нуля.");
        return false;
    }
    if (!QFileInfo(req.pdfPath).isFile()) {
        out.error = QStringLiteral("PDF-файл не найден: %1").arg(req.pdfPath);
        return false;
    }
    PdfFile file;
    if (!file.open(req.pdfPath, out.error)) return false;
    out.pageCount = file.pages().size();
    if (req.pageNumber < 1 || req.pageNumber > out.pageCount) {
        out.error = QStringLiteral("Страница %1 выходит за пределы документа (1..%2).").arg(req.pageNumber).arg(out.pageCount);
        return false;
    }
    const PageNode &page = file.pages().at(req.pageNumber - 1);
    out.pageNumber = req.pageNumber;
    out.rotationDegrees = page.geometry.rotationDegrees;
    out.drawingScale = req.drawingScale;
    const QTransform toMm = pageToMm(page.geometry, out.pageMm);

    Interpreter in(file, req, out);
    in.readHiddenLayers();
    in.run(page, toMm);
    if (in.cancelled) {
        out.error = QStringLiteral("Извлечение векторной геометрии остановлено пользователем.");
        return false;
    }
    if (in.damaged || file.damaged()) out.limitations.append(QStringLiteral("PDF повреждён или часть его потоков не поддерживается: геометрия может быть неполной."));
    if (in.truncated) out.limitations.append(QStringLiteral("Достигнут предел %1 объектов: геометрия неполная.").arg(kMaxEntities));

    if (!out.hiddenLayers.isEmpty()) {
        out.limitations.append(QStringLiteral("Слои, выключенные в PDF, не перенесены: %1.").arg(out.hiddenLayers.join(QStringLiteral(", "))));
    }
    if (out.rasterImagesCount > 0 && out.vectorPathsCount > 0) {
        out.limitations.append(QStringLiteral("Растровые изображения на листе (%1) не перенесены.").arg(out.rasterImagesCount));
    }
    if (in.annotationsWithoutLook > 0) {
        out.limitations.append(QStringLiteral("Примечания PDF без сохранённого изображения (%1) не перенесены.").arg(in.annotationsWithoutLook));
    }

    // Cap height of common fonts is close to 0.72 em; DXF text height is a cap height.
    constexpr double kCapHeight = 0.72;
    out.textSource = QStringLiteral("none");
    auto addText = [&](QPointF paper, double em, double angleDeg, const QString &t, QRgb color, const QString &src, double factor) {
        AiPdfVectorEntity e;
        e.kind = AiPdfVectorEntity::Kind::Text;
        e.points = {paper * req.drawingScale};
        e.text = t;
        e.textHeight = qMax(0.01, em * kCapHeight * req.drawingScale);
        e.rotationDeg = angleDeg < -1e-6 ? angleDeg + 360.0 : qMax(0.0, angleDeg);
        e.widthFactor = factor;
        e.color = color;
        e.sourceLayer = src;
        out.whiteInkCount += (color & 0xFFFFFF) == 0xFFFFFF;
        out.entities.append(e);
    };
    if (req.includeText && in.undecodable == 0) {
        for (const TextRun &r : std::as_const(in.runs)) addText(r.start, r.em, qRadiansToDegrees(r.angle), r.text, r.color, r.source, r.widthFactor);
        if (!in.runs.isEmpty()) out.textSource = QStringLiteral("content_stream");
    } else if (req.includeText) {
        // Fonts without a usable ToUnicode map: PDFium knows more encodings but not the rotation.
        QPdfDocument pdf;
        QString err;
        if (AiPdfDocumentReader::ensurePdfRuntime(&err) && pdf.load(req.pdfPath) == QPdfDocument::Error::None) {
            for (const AiPdfTextFragment &fr : AiPdfDocumentReader::extractTextLayer(pdf, req.pageNumber - 1, {}, 0, nullptr, &page.geometry)) {
                const QRectF n = fr.region.normalizedRect;
                const double h = n.height() * out.pageMm.height();
                addText(QPointF(n.left() * out.pageMm.width(), (1.0 - n.bottom()) * out.pageMm.height()),
                        h / kCapHeight, 0.0, fr.text, 0xFF000000, {}, 1.0);
            }
            out.textSource = QStringLiteral("qpdf_text_layer");
            out.limitations.append(QStringLiteral("Кодировка части шрифтов нестандартная: текст взят из текстового слоя, поворот надписей не восстановлен."));
        } else {
            out.limitations.append(QStringLiteral("Текст с нестандартной кодировкой не извлечён."));
        }
    }

    if (out.whiteInkCount > 0) {
        out.limitations.append(QStringLiteral("Белые линии и надписи (%1) вынесены на слой PDF_WHITE: на белом листе они не видны.").arg(out.whiteInkCount));
    }

    double x0 = 1e18, y0 = 1e18, x1 = -1e18, y1 = -1e18;
    const QString mode = req.layerMode.trimmed().toLower();
    for (AiPdfVectorEntity &e : out.entities) {
        e.layer = layerFor(e, mode);
        for (const QPointF &p : std::as_const(e.points)) {
            x0 = qMin(x0, p.x() - e.radius); y0 = qMin(y0, p.y() - e.radius);
            x1 = qMax(x1, p.x() + e.radius); y1 = qMax(y1, p.y() + e.radius);
        }
    }
    if (x1 >= x0) out.modelExtents = QRectF(x0, y0, x1 - x0, y1 - y0);

    out.isRasterOnlyScan = out.vectorPathsCount == 0 && out.rasterImagesCount > 0;
    if (out.isRasterOnlyScan && req.vectorizeRasterScans) {
        QString pdfErr;
        if (!AiPdfDocumentReader::ensurePdfRuntime(&pdfErr)) {
            out.limitations.append(QStringLiteral("Не удалось векторизовать растровый скан: %1").arg(pdfErr));
        } else {
            QImage rendered;
            double effectiveDpi = static_cast<double>(qBound(150, req.rasterVectorizeDpi, 600));
            {
                QPdfDocument pdf;
                if (pdf.load(req.pdfPath) != QPdfDocument::Error::None) {
                    pdfErr = QStringLiteral("Не удалось открыть PDF через QtPdf для рендера скана.");
                } else {
                    const int pgIdx = req.pageNumber - 1;
                    const QSizeF ptSize = pdf.pagePointSize(pgIdx);
                    const double wPt = ptSize.width() > 1.0 ? ptSize.width() : (out.pageMm.width() / kMmPerPt);
                    const double hPt = ptSize.height() > 1.0 ? ptSize.height() : (out.pageMm.height() / kMmPerPt);
                    int pxW = qMax(64, qRound(wPt * effectiveDpi / 72.0));
                    int pxH = qMax(64, qRound(hPt * effectiveDpi / 72.0));
                    const int maxDim = qBound(512, req.rasterOptions.maxDimensionPx, 10000);
                    if (pxW > maxDim || pxH > maxDim) {
                        const double scale = static_cast<double>(maxDim) / static_cast<double>(qMax(pxW, pxH));
                        pxW = qMax(64, qRound(pxW * scale));
                        pxH = qMax(64, qRound(pxH * scale));
                    }
                    if (out.pageMm.width() > 1.0) {
                        effectiveDpi = static_cast<double>(pxW) * 25.4 / out.pageMm.width();
                    }
                    rendered = pdf.render(pgIdx, QSize(pxW, pxH));
                }
            }
            if (AiToolCancellation::isCancelled()) {
                out.error = QStringLiteral("Векторизация растрового скана PDF остановлена пользователем.");
                return false;
            }
            if (!rendered.isNull()) {
                AiRasterVectorizeOptions ropts = req.rasterOptions;
                ropts.dpi = effectiveDpi;
                ropts.drawingScale = req.drawingScale;
                ropts.enableOcr = req.includeText && req.rasterOptions.enableOcr;
                if (!AiRasterToCadVectorizer::vectorizeImage(rendered, ropts, out.rasterVectorization)) {
                    if (AiToolCancellation::isCancelled()) {
                        out.error = out.rasterVectorization.error;
                        return false;
                    }
                    out.limitations.append(QStringLiteral("Авто-векторизация скана завершилась с ошибкой: %1")
                                               .arg(out.rasterVectorization.error));
                } else if (out.rasterVectorization.hasGeometry()) {
                    out.rasterVectorized = true;
                    out.modelExtents = out.rasterVectorization.modelExtentsMm;
                    if (out.textSource == QLatin1String("none") && !out.rasterVectorization.texts.isEmpty()) {
                        out.textSource = QStringLiteral("raster_ocr");
                    }
                    for (const QString &lim : std::as_const(out.rasterVectorization.limitations)) {
                        out.limitations.append(lim);
                    }
                } else {
                    out.limitations.append(QStringLiteral("Авто-векторизация скана не обнаружила векторных примитивов на странице."));
                }
            } else {
                out.limitations.append(pdfErr.isEmpty()
                                           ? QStringLiteral("Не удалось отрендерить страницу скана PDF для векторизации.")
                                           : pdfErr);
            }
        }
    } else if (out.isRasterOnlyScan) {
        out.limitations.append(QStringLiteral("Страница является растровым сканом: векторных линий нет, для работы в CAD нужна векторизация или исходный чертёж."));
    }
    out.ok = true;
    return true;
}

bool AiPdfVectorExtractor::writeDxf(const AiPdfVectorPage &page, const QString &dxfPath, bool allowOverwrite, QString *errOut)
{
    if (page.ok && page.rasterVectorized) {
        return AiRasterToCadVectorizer::writeDxf(page.rasterVectorization, dxfPath, allowOverwrite, errOut);
    }
    auto fail = [&](const QString &m) {
        if (errOut) *errOut = m;
        return false;
    };
    if (!page.ok || page.entities.isEmpty()) return fail(QStringLiteral("На странице нет векторной геометрии для записи в DXF."));
    if (!allowOverwrite && QFileInfo::exists(dxfPath)) return fail(QStringLiteral("Файл DXF уже существует: %1").arg(dxfPath));
    const QString dir = QFileInfo(dxfPath).absolutePath();
    if (!QDir().mkpath(dir)) return fail(QStringLiteral("Не удалось создать каталог: %1").arg(dir));

    const QString staged = dir + QStringLiteral("/.aidxf_%1.dxf").arg(QUuid::createUuid().toString(QUuid::Id128).left(10));
    AiOwnedTempFile guard(staged);
    const QByteArray data = DxfWriter().write(page);
    QFile f(staged);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.flush()) {
        f.close();
        return fail(QStringLiteral("Не удалось записать DXF: %1").arg(dxfPath));
    }
    f.close();
    QString err;
    if (!AiFileBoundaryPolicy::atomicReplaceFile(staged, dxfPath, allowOverwrite, &err)) return fail(err);
    return true;
}
