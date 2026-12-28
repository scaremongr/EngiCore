#include "AiPdfMerger.h"

#include "AiFileBoundaryPolicy.h"
#include "AiPdfObjects.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QPainter>
#include <QTransform>
#include <QUuid>
#include <QtMath>
#include <memory>
#include <vector>

using namespace AiPdfObjects;

namespace {

constexpr double kPtPerMm = 72.0 / 25.4;

PdfObj numObj(double v)
{
    PdfObj o;
    o.type = PdfObj::Num;
    o.num = v;
    return o;
}

PdfObj nameObj(const char *n)
{
    PdfObj o;
    o.type = PdfObj::Name;
    o.bytes = n;
    return o;
}

PdfObj arrayObj(const QList<PdfObj> &items = {})
{
    PdfObj o;
    o.type = PdfObj::Array;
    o.array = items;
    return o;
}

PdfObj dictObj()
{
    PdfObj o;
    o.type = PdfObj::Dict;
    return o;
}

PdfObj textObj(const QString &s)
{
    PdfObj o;
    o.type = PdfObj::Str;
    o.bytes = QByteArray("\xFE\xFF", 2);
    for (const QChar c : s) {
        o.bytes += char(c.unicode() >> 8);
        o.bytes += char(c.unicode() & 0xFF);
    }
    return o;
}

QList<QByteArray> sortedKeys(const PdfObj &o)
{
    QList<QByteArray> k = o.dict.keys();
    std::sort(k.begin(), k.end());
    return k;
}

QString sizeKey(double wMm, double hMm) { return QStringLiteral("%1x%2").arg(qRound(wMm)).arg(qRound(hMm)); }

/// Writes objects one after another and keeps their offsets for the cross-reference table.
class ObjectWriter
{
public:
    explicit ObjectWriter(const QString &path) : mFile(path) {}

    bool open()
    {
        if (!mFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        raw("%PDF-1.7\n%\xE2\xE3\xCF\xD3\n");
        return true;
    }
    int alloc()
    {
        mOffsets.append(0);
        return int(mOffsets.size());
    }
    void put(int id, const PdfObj &o)
    {
        mOffsets[id - 1] = mPos;
        QByteArray head = QByteArray::number(id) + " 0 obj\n";
        if (o.type == PdfObj::Stream) {
            PdfObj d = o;
            d.bytes.clear();
            d.dict.insert("Length", numObj(double(o.bytes.size())));
            raw(head + serialize(d) + "\nstream\n");
            raw(o.bytes);
            raw("\nendstream\nendobj\n");
        } else {
            raw(head + serialize(o) + "\nendobj\n");
        }
    }
    int add(const PdfObj &o)
    {
        const int id = alloc();
        put(id, o);
        return id;
    }
    bool finish(int rootId, int infoId)
    {
        const qint64 xref = mPos;
        QByteArray t = "xref\n0 " + QByteArray::number(mOffsets.size() + 1) + "\n0000000000 65535 f \n";
        for (qint64 off : std::as_const(mOffsets)) {
            t += off > 0 ? QByteArray::number(off).rightJustified(10, '0') + " 00000 n \n" : QByteArray("0000000000 65535 f \n");
        }
        PdfObj trailer = dictObj();
        trailer.dict.insert("Size", numObj(double(mOffsets.size() + 1)));
        trailer.dict.insert("Root", refTo(rootId));
        trailer.dict.insert("Info", refTo(infoId));
        PdfObj id;
        id.type = PdfObj::Str;
        id.bytes = mHash.result().left(16);
        trailer.dict.insert("ID", arrayObj({id, id}));
        raw(t + "trailer\n" + serialize(trailer) + "\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n");
        mFile.close();
        return mGood && mFile.error() == QFileDevice::NoError;
    }

private:
    void raw(const QByteArray &b)
    {
        mGood = mGood && mFile.write(b) == b.size();
        mHash.addData(b);
        mPos += b.size();
    }

    QFile mFile;
    QCryptographicHash mHash{QCryptographicHash::Sha256};
    QList<qint64> mOffsets;
    qint64 mPos = 0;
    bool mGood = true;
};

struct Source
{
    PdfFile file;
    QString label;
    int number = 0;              // 1-based position of its first use in `sources`
    QHash<int, int> map;         // object number here -> object number in the volume, 0 = not carried over
    QList<QPair<int, int>> queue;
    QHash<int, QByteArray> renamed; // root form field -> new partial name
    QList<int> formRoots;
    QHash<QByteArray, PdfObj> dests;
    bool destsRead = false;
};

struct Outline
{
    PdfObj title, dest, color, flags;
    QList<Outline> kids;
};

/// One entry of `sources`: the same file may be used several times.
struct Use
{
    int source = -1;             // index of a Source, -1 for an image
    QString path;
    QString label;
    QList<int> pages0;
    QList<int> pageIds;
    QHash<int, int> pageMap;     // page object number in the source -> page of this use
    int startPage = 1;
};

class Merger
{
public:
    explicit Merger(const QJsonObject &args) : mArgs(args) {}
    QJsonObject run();

private:
    bool plan(QString &err);
    bool copyPages(const Use &u, QString &err);
    bool addImage(const Use &u, QString &err);
    void addPageRecord(double wMm, double hMm, const QString &label, int sourcePage);

    PdfObj remap(Source &s, const PdfObj &o, const QHash<int, int> *local = nullptr, int depth = 0);
    void drain(Source &s);
    PdfObj finishFieldDict(Source &s, int oldId, PdfObj d);

    PdfObj inherited(Source &s, const PdfObj &page, const char *key);
    PdfObj annotation(Source &s, const Use &u, const PdfObj &a, int oldId, int pageId, const QHash<int, int> &local, bool &keep);
    PdfObj destination(Source &s, const Use &u, const PdfObj &v);
    void readNamedDests(Source &s);
    void readNameTree(Source &s, const PdfObj &node, QHash<QByteArray, PdfObj> &out, QSet<int> &seen, int depth);
    QList<Outline> outlines(Source &s, const Use &u, PdfObj item, QSet<int> &seen, int depth);
    int writeOutlines(const QList<Outline> &items, int parentId, int &firstId, int &lastId);
    void planForms();
    PdfObj mergedForm();
    PdfObj mergedLayers();
    void warn(const QString &w) { if (!mWarnings.contains(w)) mWarnings.append(w); }

    QJsonObject mArgs;
    std::unique_ptr<ObjectWriter> mOut;
    std::vector<std::unique_ptr<Source>> mSources;
    QList<Use> mUses;
    QList<int> mPageIds;
    QJsonArray mPages;
    QJsonArray mSourceInfo;
    QSet<QString> mSizes;
    QStringList mWarnings;
    QHash<QByteArray, int> mStreams;
    QHash<int, QSet<int>> mWrittenAnnots;
    int mPagesRoot = 0;
    int mDroppedLinks = 0;
    int mSignatures = 0;
    int mOutlineItems = 0;
};

// ── Copying objects ─────────────────────────────────────────────────────────
PdfObj Merger::remap(Source &s, const PdfObj &o, const QHash<int, int> *local, int depth)
{
    if (depth > 100) return {};
    if (o.type == PdfObj::Ref) {
        const int id = int(o.num);
        if (local && local->contains(id)) return refTo(local->value(id));
        const auto known = s.map.constFind(id);
        if (known != s.map.constEnd()) return *known > 0 ? refTo(*known) : PdfObj();
        const PdfObj target = s.file.resolve(o);
        const PdfObj type = target.dict.value("Type");
        if (target.type == PdfObj::Null || type.isName("Pages") || type.isName("Catalog")) {
            s.map.insert(id, 0);
            return {};
        }
        // Fonts and images repeated in several files are stored once.
        QByteArray key;
        if (target.type == PdfObj::Stream && target.bytes.size() > 512) {
            const bool plain = std::none_of(target.dict.constBegin(), target.dict.constEnd(), [](const PdfObj &v) {
                return v.type == PdfObj::Ref || v.type == PdfObj::Array || v.type == PdfObj::Dict;
            });
            if (plain) {
                PdfObj head = target;
                head.bytes.clear();
                key = QCryptographicHash::hash(serialize(head) + '\n' + target.bytes, QCryptographicHash::Sha256);
                if (const int same = mStreams.value(key)) {
                    s.map.insert(id, same);
                    return refTo(same);
                }
            }
        }
        const int fresh = mOut->alloc();
        if (!key.isEmpty()) mStreams.insert(key, fresh);
        s.map.insert(id, fresh);
        s.queue.append({id, fresh});
        return refTo(fresh);
    }
    if (o.type == PdfObj::Array) {
        PdfObj out = arrayObj();
        out.array.reserve(o.array.size());
        for (const PdfObj &a : o.array) out.array.append(remap(s, a, local, depth + 1));
        return out;
    }
    if (o.hasDict()) {
        PdfObj out = o;
        out.dict.clear();
        for (const QByteArray &k : sortedKeys(o)) {
            if (k == "StructParent" || k == "StructParents" || (o.type == PdfObj::Stream && k == "Length")) continue;
            PdfObj v = remap(s, o.dict.value(k), local, depth + 1);
            if (v.type == PdfObj::Null) continue;
            if (k == "Kids") {
                v.array.erase(std::remove_if(v.array.begin(), v.array.end(),
                                             [](const PdfObj &x) { return x.type == PdfObj::Null; }), v.array.end());
            }
            out.dict.insert(k, v);
        }
        return out;
    }
    return o;
}

PdfObj Merger::finishFieldDict(Source &s, int oldId, PdfObj d)
{
    if (s.renamed.contains(oldId)) {
        PdfObj t;
        t.type = PdfObj::Str;
        t.bytes = s.renamed.value(oldId);
        d.dict.insert("T", t);
    }
    if (d.dict.value("FT").isName("Sig") && d.dict.contains("V")) {
        d.dict.remove("V"); // A copied signature can only be reported as broken; its stamp stays visible.
        ++mSignatures;
    }
    return d;
}

void Merger::drain(Source &s)
{
    while (!s.queue.isEmpty()) {
        const QPair<int, int> next = s.queue.takeFirst();
        PdfObj o = remap(s, s.file.resolve(refTo(next.first)));
        if (o.type == PdfObj::Dict) o = finishFieldDict(s, next.first, o);
        mOut->put(next.second, o);
    }
}

PdfObj Merger::inherited(Source &s, const PdfObj &page, const char *key)
{
    PdfObj node = page;
    for (int i = 0; i < 64 && node.hasDict(); ++i) {
        if (node.dict.contains(key)) return node.dict.value(key);
        node = s.file.get(node, "Parent");
    }
    return {};
}

// ── Links and bookmarks ─────────────────────────────────────────────────────
void Merger::readNameTree(Source &s, const PdfObj &node, QHash<QByteArray, PdfObj> &out, QSet<int> &seen, int depth)
{
    if (!node.hasDict() || depth > 64 || out.size() > 500000) return;
    const PdfObj names = s.file.get(node, "Names");
    for (int i = 0; i + 1 < names.array.size(); i += 2) out.insert(s.file.resolve(names.array.at(i)).bytes, names.array.at(i + 1));
    const PdfObj kids = s.file.get(node, "Kids");
    for (const PdfObj &k : kids.array) {
        if (k.type == PdfObj::Ref) {
            if (seen.contains(int(k.num))) continue;
            seen.insert(int(k.num));
        }
        readNameTree(s, s.file.resolve(k), out, seen, depth + 1);
    }
}

void Merger::readNamedDests(Source &s)
{
    s.destsRead = true;
    const PdfObj root = s.file.resolve(s.file.trailer().value("Root"));
    const PdfObj old = s.file.get(root, "Dests");
    for (auto it = old.dict.constBegin(); it != old.dict.constEnd(); ++it) s.dests.insert(it.key(), it.value());
    QSet<int> seen;
    readNameTree(s, s.file.get(s.file.get(root, "Names"), "Dests"), s.dests, seen, 0);
}

/// An explicit destination in the volume, or Null when its page was not taken.
PdfObj Merger::destination(Source &s, const Use &u, const PdfObj &v)
{
    PdfObj d = s.file.resolve(v);
    if (d.type == PdfObj::Name || d.type == PdfObj::Str) {
        if (!s.destsRead) readNamedDests(s);
        d = s.file.resolve(s.dests.value(d.bytes));
    }
    if (d.hasDict()) d = s.file.get(d, "D");
    if (d.type != PdfObj::Array || d.array.isEmpty()) return {};
    PdfObj page = d.array.first();
    if (page.isNum()) {
        const int i = int(page.num);
        if (i < 0 || i >= s.file.pages().size()) return {};
        page = s.file.pages().at(i).ref;
    }
    if (page.type != PdfObj::Ref) return {};
    const int id = u.pageMap.contains(int(page.num)) ? u.pageMap.value(int(page.num)) : s.map.value(int(page.num));
    if (id <= 0) return {};
    PdfObj out = arrayObj({refTo(id)});
    for (int i = 1; i < d.array.size(); ++i) out.array.append(remap(s, s.file.resolve(d.array.at(i))));
    return out;
}

PdfObj Merger::annotation(Source &s, const Use &u, const PdfObj &a, int oldId, int pageId, const QHash<int, int> &local, bool &keep)
{
    keep = true;
    PdfObj rest = a;
    rest.type = PdfObj::Dict;
    rest.dict.remove("P");
    const PdfObj action = s.file.get(a, "A");
    const bool goTo = s.file.get(action, "S").isName("GoTo");
    if (goTo) rest.dict.remove("A");
    rest.dict.remove("Dest");
    PdfObj out = finishFieldDict(s, oldId, remap(s, rest, &local));
    out.dict.insert("P", refTo(pageId));
    if (goTo || a.dict.contains("Dest")) {
        const PdfObj d = destination(s, u, goTo ? action.dict.value("D") : a.dict.value("Dest"));
        if (d.type == PdfObj::Null) {
            ++mDroppedLinks;
            keep = !s.file.get(a, "Subtype").isName("Link");
        } else {
            out.dict.insert("Dest", d);
            if (!s.file.get(a, "Subtype").isName("Link")) {
                out.dict.remove("Dest");
                PdfObj act = dictObj();
                act.dict.insert("S", nameObj("GoTo"));
                act.dict.insert("D", d);
                out.dict.insert("A", act);
            }
        }
    }
    return out;
}

QList<Outline> Merger::outlines(Source &s, const Use &u, PdfObj item, QSet<int> &seen, int depth)
{
    QList<Outline> list;
    while (item.type == PdfObj::Ref && depth < 32 && seen.size() < 50000 && !seen.contains(int(item.num))) {
        seen.insert(int(item.num));
        const PdfObj d = s.file.resolve(item);
        if (!d.hasDict()) break;
        Outline o;
        o.title = s.file.get(d, "Title");
        o.color = remap(s, s.file.get(d, "C"));
        o.flags = s.file.get(d, "F");
        if (d.dict.contains("Dest")) o.dest = destination(s, u, d.dict.value("Dest"));
        else if (s.file.get(s.file.get(d, "A"), "S").isName("GoTo")) o.dest = destination(s, u, s.file.get(d, "A").dict.value("D"));
        o.kids = outlines(s, u, d.dict.value("First"), seen, depth + 1);
        if (o.title.type == PdfObj::Str && (o.dest.type != PdfObj::Null || !o.kids.isEmpty())) list.append(o);
        item = d.dict.value("Next");
    }
    return list;
}

int Merger::writeOutlines(const QList<Outline> &items, int parentId, int &firstId, int &lastId)
{
    QList<int> ids;
    for (int i = 0; i < items.size(); ++i) ids.append(mOut->alloc());
    for (int i = 0; i < items.size(); ++i) {
        const Outline &o = items.at(i);
        PdfObj d = dictObj();
        d.dict.insert("Title", o.title);
        d.dict.insert("Parent", refTo(parentId));
        if (o.dest.type != PdfObj::Null) d.dict.insert("Dest", o.dest);
        if (o.color.type == PdfObj::Array) d.dict.insert("C", o.color);
        if (o.flags.isNum()) d.dict.insert("F", o.flags);
        if (i > 0) d.dict.insert("Prev", refTo(ids.at(i - 1)));
        if (i + 1 < ids.size()) d.dict.insert("Next", refTo(ids.at(i + 1)));
        if (!o.kids.isEmpty()) {
            int f = 0, l = 0;
            const int n = writeOutlines(o.kids, ids.at(i), f, l);
            d.dict.insert("First", refTo(f));
            d.dict.insert("Last", refTo(l));
            d.dict.insert("Count", numObj(-n)); // collapsed
        }
        mOut->put(ids.at(i), d);
        ++mOutlineItems;
    }
    firstId = ids.value(0);
    lastId = ids.isEmpty() ? 0 : ids.last();
    return int(ids.size());
}

// ── Form fields and layers ──────────────────────────────────────────────────
void Merger::planForms()
{
    QSet<QByteArray> taken;
    for (auto &sp : mSources) {
        Source &s = *sp;
        const PdfObj form = s.file.get(s.file.resolve(s.file.trailer().value("Root")), "AcroForm");
        if (!form.hasDict() || s.file.get(form, "Fields").array.isEmpty()) continue;
        QSet<int> roots;
        for (int p = 0; p < s.file.pages().size(); ++p) {
            const PageNode &pn = s.file.pages().at(p);
            if (s.map.value(int(pn.ref.num)) <= 0) continue;
            const PdfObj annots = s.file.get(pn.dict, "Annots");
            for (const PdfObj &ar : annots.array) {
                if (ar.type != PdfObj::Ref || !s.file.get(s.file.resolve(ar), "Subtype").isName("Widget")) continue;
                PdfObj ref = ar;
                for (int i = 0; i < 64; ++i) {
                    const PdfObj up = s.file.resolve(ref).dict.value("Parent");
                    if (up.type != PdfObj::Ref || !s.file.resolve(up).hasDict()) break;
                    ref = up;
                }
                const int id = int(ref.num);
                if (roots.contains(id)) continue;
                roots.insert(id);
                s.formRoots.append(id);
                const QByteArray name = s.file.get(s.file.resolve(ref), "T").bytes;
                if (name.isEmpty()) continue;
                if (taken.contains(name)) {
                    const bool wide = name.startsWith("\xFE\xFF");
                    QByteArray fresh;
                    for (int k = s.number; fresh.isEmpty() || taken.contains(fresh); ++k) {
                        const QByteArray tail = '_' + QByteArray::number(k);
                        fresh = name;
                        for (char c : tail) { if (wide) fresh += '\0'; fresh += c; }
                    }
                    s.renamed.insert(id, fresh);
                    taken.insert(fresh);
                } else {
                    taken.insert(name);
                }
            }
        }
        if (!s.renamed.isEmpty()) {
            warn(QStringLiteral("Источник #%1 (%2): переименовано полей формы, совпавших по имени с полями других источников: %3.")
                     .arg(s.number).arg(s.label).arg(s.renamed.size()));
        }
    }
}

PdfObj Merger::mergedForm()
{
    PdfObj form = dictObj(), fields = arrayObj(), dr = dictObj();
    for (auto &sp : mSources) {
        Source &s = *sp;
        if (s.formRoots.isEmpty()) continue;
        const PdfObj src = s.file.get(s.file.resolve(s.file.trailer().value("Root")), "AcroForm");
        for (int id : std::as_const(s.formRoots)) {
            const PdfObj r = remap(s, refTo(id));
            if (r.type == PdfObj::Ref) fields.array.append(r);
        }
        const PdfObj res = s.file.get(src, "DR");
        for (const QByteArray &cat : sortedKeys(res)) {
            const PdfObj part = s.file.get(res, cat.constData());
            if (!part.hasDict()) continue;
            PdfObj into = dr.dict.value(cat);
            into.type = PdfObj::Dict;
            for (const QByteArray &k : sortedKeys(part)) {
                if (!into.dict.contains(k)) into.dict.insert(k, remap(s, part.dict.value(k)));
            }
            dr.dict.insert(cat, into);
        }
        if (!form.dict.contains("DA") && src.dict.contains("DA")) form.dict.insert("DA", s.file.get(src, "DA"));
        if (s.file.get(src, "NeedAppearances").num != 0.0) form.dict.insert("NeedAppearances", s.file.get(src, "NeedAppearances"));
    }
    if (fields.array.isEmpty()) return {};
    form.dict.insert("Fields", fields);
    if (!dr.dict.isEmpty()) form.dict.insert("DR", dr);
    return form;
}

PdfObj Merger::mergedLayers()
{
    PdfObj all = arrayObj(), off = arrayObj(), order = arrayObj(), radio = arrayObj(), locked = arrayObj(), usage = arrayObj();
    for (auto &sp : mSources) {
        Source &s = *sp;
        const PdfObj props = s.file.get(s.file.resolve(s.file.trailer().value("Root")), "OCProperties");
        const PdfObj groups = s.file.get(props, "OCGs");
        if (groups.array.isEmpty()) continue;
        const PdfObj d = s.file.get(props, "D");
        const PdfObj on = s.file.get(d, "ON"), offSrc = s.file.get(d, "OFF");
        const bool baseOff = s.file.get(d, "BaseState").isName("OFF");
        const auto has = [](const PdfObj &list, const PdfObj &ref) {
            return std::any_of(list.array.constBegin(), list.array.constEnd(),
                               [&](const PdfObj &x) { return x.type == PdfObj::Ref && int(x.num) == int(ref.num); });
        };
        PdfObj plain = arrayObj();
        for (const PdfObj &g : groups.array) {
            if (g.type != PdfObj::Ref) continue;
            const PdfObj r = remap(s, g);
            if (r.type != PdfObj::Ref) continue;
            all.array.append(r);
            plain.array.append(r);
            if (baseOff ? !has(on, g) : has(offSrc, g)) off.array.append(r);
        }
        const PdfObj tree = s.file.get(d, "Order");
        order.array.append(textObj(s.label));
        order.array.append(tree.array.isEmpty() ? plain : remap(s, tree));
        radio.array += remap(s, s.file.get(d, "RBGroups")).array;
        locked.array += remap(s, s.file.get(d, "Locked")).array;
        usage.array += remap(s, s.file.get(d, "AS")).array;
    }
    if (all.array.isEmpty()) return {};
    PdfObj d = dictObj(), props = dictObj();
    d.dict.insert("Order", order);
    d.dict.insert("OFF", off);
    if (!radio.array.isEmpty()) d.dict.insert("RBGroups", radio);
    if (!locked.array.isEmpty()) d.dict.insert("Locked", locked);
    if (!usage.array.isEmpty()) d.dict.insert("AS", usage);
    props.dict.insert("OCGs", all);
    props.dict.insert("D", d);
    return props;
}

// ── Pages ───────────────────────────────────────────────────────────────────
void Merger::addPageRecord(double wMm, double hMm, const QString &label, int sourcePage)
{
    mSizes.insert(sizeKey(wMm, hMm));
    mPages.append(QJsonObject{
        {QStringLiteral("page"), mPages.size() + 1},
        {QStringLiteral("width_mm"), std::round(wMm * 10.0) / 10.0},
        {QStringLiteral("height_mm"), std::round(hMm * 10.0) / 10.0},
        {QStringLiteral("orientation"), wMm >= hMm ? QStringLiteral("landscape") : QStringLiteral("portrait")},
        {QStringLiteral("source"), label},
        {QStringLiteral("source_page"), sourcePage}});
}

bool Merger::copyPages(const Use &u, QString &err)
{
    Source &s = *mSources.at(size_t(u.source));
    for (int i = 0; i < u.pages0.size(); ++i) {
        if (AiToolCancellation::isCancelled()) {
            err = QStringLiteral("Сшивка PDF-тома остановлена пользователем.");
            return false;
        }
        const PageNode &pn = s.file.pages().at(u.pages0.at(i));
        const int pageId = u.pageIds.at(i);
        PdfObj rest = pn.dict;
        rest.type = PdfObj::Dict;
        for (const char *k : {"Parent", "Annots", "B", "PieceInfo", "Thumb", "Metadata"}) rest.dict.remove(k);
        PdfObj page = remap(s, rest);
        for (const char *k : {"Resources", "MediaBox", "CropBox", "Rotate"}) {
            if (page.dict.contains(k)) continue;
            const PdfObj v = remap(s, inherited(s, pn.dict, k));
            if (v.type != PdfObj::Null) page.dict.insert(k, v);
        }
        if (!page.dict.contains("MediaBox")) page.dict.insert("MediaBox", arrayObj({numObj(0), numObj(0), numObj(612), numObj(792)}));
        if (!page.dict.contains("Resources")) page.dict.insert("Resources", dictObj());
        page.dict.insert("Type", nameObj("Page"));
        page.dict.insert("Parent", refTo(mPagesRoot));

        const PdfObj annots = s.file.get(pn.dict, "Annots");
        if (!annots.array.isEmpty()) {
            const bool first = s.map.value(int(pn.ref.num)) == pageId;
            QHash<int, int> local;
            for (const PdfObj &ar : annots.array) {
                if (ar.type != PdfObj::Ref) continue;
                const int id = int(ar.num);
                local.insert(id, first && s.map.value(id) > 0 ? s.map.value(id) : mOut->alloc());
            }
            PdfObj list = arrayObj();
            for (const PdfObj &ar : annots.array) {
                const PdfObj a = s.file.resolve(ar);
                if (!a.hasDict()) continue;
                const int old = ar.type == PdfObj::Ref ? int(ar.num) : -1;
                bool keep = true;
                const PdfObj out = annotation(s, u, a, old, pageId, local, keep);
                const int id = old >= 0 ? local.value(old) : mOut->alloc();
                mOut->put(id, keep ? out : dictObj());
                if (keep) list.array.append(refTo(id));
            }
            if (!list.array.isEmpty()) page.dict.insert("Annots", list);
        }
        mOut->put(pageId, page);
        drain(s);

        const AiPdfPageGeometry &g = pn.geometry;
        const bool turned = g.rotationDegrees == 90 || g.rotationDegrees == 270;
        const double w = (turned ? g.box.height() : g.box.width()) * g.userUnit / kPtPerMm;
        const double h = (turned ? g.box.width() : g.box.height()) * g.userUnit / kPtPerMm;
        addPageRecord(w, h, u.label, u.pages0.at(i) + 1);
    }
    return true;
}

/// Standard sheet that holds a picture of this size at 1:1; smaller pictures go on A4.
QSizeF sheetFor(double wMm, double hMm)
{
    static const double sizes[][2] = {{210, 297}, {297, 420}, {420, 594}, {594, 841}, {841, 1189}};
    const double lo = qMin(wMm, hMm), hi = qMax(wMm, hMm);
    for (const auto &f : sizes) {
        if (lo <= f[0] * 1.03 && hi <= f[1] * 1.03) return wMm > hMm ? QSizeF(f[1], f[0]) : QSizeF(f[0], f[1]);
    }
    return QSizeF(wMm, hMm);
}

QByteArray flate(const QByteArray &data) { return qCompress(data, 6).mid(4); }

/// PDF image XObject without loss: JPEG data as it is, everything else with Flate.
PdfObj imageObject(const QImage &src)
{
    QImage img = src;
    if (img.hasAlphaChannel()) {
        QImage white(img.size(), QImage::Format_RGB32);
        white.setDotsPerMeterX(img.dotsPerMeterX());
        white.setDotsPerMeterY(img.dotsPerMeterY());
        white.fill(Qt::white);
        QPainter p(&white);
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        p.drawImage(QRect(QPoint(0, 0), img.size()), img);
        p.end();
        img = white;
    }
    const bool bits = img.depth() == 1;
    const bool gray = !bits && img.allGray();
    const int comps = gray ? 1 : 3;
    const int w = img.width(), h = img.height();
    const qsizetype row = bits ? (w + 7) / 8 : qsizetype(w) * comps;
    if (bits) {
        img = img.convertToFormat(QImage::Format_Mono);
        // One bit per pixel, 1 = white.
        if (qGray(img.color(1)) < qGray(img.color(0))) img.invertPixels();
    } else {
        img = img.convertToFormat(gray ? QImage::Format_Grayscale8 : QImage::Format_RGB888);
    }
    QByteArray raw;
    raw.reserve((row + 1) * h);
    QByteArray prev(row, '\0');
    for (int y = 0; y < h; ++y) {
        const QByteArray line(reinterpret_cast<const char *>(img.constScanLine(y)), row);
        raw += '\x02'; // PNG "up" predictor
        for (qsizetype i = 0; i < row; ++i) raw += char(uchar(line.at(i)) - uchar(prev.at(i)));
        prev = line;
    }
    PdfObj x;
    x.type = PdfObj::Stream;
    x.bytes = flate(raw);
    x.dict.insert("Filter", nameObj("FlateDecode"));
    PdfObj parms = dictObj();
    parms.dict.insert("Predictor", numObj(15));
    parms.dict.insert("Colors", numObj(bits ? 1 : comps));
    parms.dict.insert("BitsPerComponent", numObj(bits ? 1 : 8));
    parms.dict.insert("Columns", numObj(w));
    x.dict.insert("DecodeParms", parms);
    x.dict.insert("ColorSpace", nameObj(bits || gray ? "DeviceGray" : "DeviceRGB"));
    x.dict.insert("BitsPerComponent", numObj(bits ? 1 : 8));
    x.dict.insert("Width", numObj(w));
    x.dict.insert("Height", numObj(h));
    return x;
}

/// Colour components of a baseline or progressive 8-bit JPEG, 0 when it has to be decoded instead.
int jpegComponents(const QByteArray &d)
{
    if (!d.startsWith("\xFF\xD8")) return 0;
    qsizetype p = 2;
    while (p + 9 < d.size()) {
        if (uchar(d.at(p)) != 0xFF) return 0;
        const uchar m = uchar(d.at(p + 1));
        if (m == 0xFF) { ++p; continue; }
        if (m == 0xC0 || m == 0xC1 || m == 0xC2) {
            const int n = uchar(d.at(p + 9));
            return uchar(d.at(p + 4)) == 8 && (n == 1 || n == 3) ? n : 0;
        }
        if (m == 0xDA || m == 0xD9 || (m >= 0xC3 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC)) return 0;
        p += 2 + (uchar(d.at(p + 2)) << 8) + uchar(d.at(p + 3));
    }
    return 0;
}

bool Merger::addImage(const Use &u, QString &err)
{
    QFile f(u.path);
    if (!f.open(QIODevice::ReadOnly)) {
        err = QStringLiteral("не удалось прочитать файл");
        return false;
    }
    const QByteArray data = f.readAll();
    f.close();
    QImageReader reader(u.path);
    reader.setDecideFormatFromContent(true);
    reader.setAutoTransform(false);
    reader.setAllocationLimit(2048);
    int frame = 0;
    for (int i = 0; i < u.pages0.size(); ++i) {
        if (AiToolCancellation::isCancelled()) {
            err = QStringLiteral("Сшивка PDF-тома остановлена пользователем.");
            return false;
        }
        const int want = u.pages0.at(i);
        if (want != frame || i > 0) {
            if (!reader.jumpToImage(want)) {
                reader.setFileName(u.path);
                for (int k = 0; k < want; ++k) if (!reader.jumpToNextImage()) break;
            }
            frame = want;
        }
        const QImageIOHandler::Transformations turn = reader.transformation();
        const QImage img = reader.read();
        if (img.isNull()) {
            err = QStringLiteral("изображение не читается (%1)").arg(reader.errorString());
            return false;
        }
        PdfObj x;
        const int comps = reader.format() == "jpeg" ? jpegComponents(data) : 0;
        if (comps > 0) {
            x.type = PdfObj::Stream;
            x.bytes = data;
            x.dict.insert("Filter", nameObj("DCTDecode"));
            x.dict.insert("ColorSpace", nameObj(comps == 1 ? "DeviceGray" : "DeviceRGB"));
            x.dict.insert("BitsPerComponent", numObj(8));
            x.dict.insert("Width", numObj(img.width()));
            x.dict.insert("Height", numObj(img.height()));
        } else {
            x = imageObject(img);
        }
        x.dict.insert("Type", nameObj("XObject"));
        x.dict.insert("Subtype", nameObj("Image"));
        const int xId = mOut->add(x);

        const bool swapped = turn.testFlag(QImageIOHandler::TransformationRotate90);
        // Screen values such as 72 and 96 dpi are what a file without a resolution gets.
        double dx = img.dotsPerMeterX() * 0.0254, dy = img.dotsPerMeterY() * 0.0254;
        if (swapped) std::swap(dx, dy);
        const double pw = swapped ? img.height() : img.width(), ph = swapped ? img.width() : img.height();
        const bool trusted = dx >= 100.0 && dy >= 100.0;
        QSizeF sheet, drawn;
        if (trusted) {
            drawn = QSizeF(pw / dx * 25.4, ph / dy * 25.4);
            sheet = sheetFor(drawn.width(), drawn.height());
            if (drawn.width() > sheet.width() || drawn.height() > sheet.height()) drawn.scale(sheet, Qt::KeepAspectRatio);
        } else {
            sheet = pw > ph ? QSizeF(297, 210) : QSizeF(210, 297);
            drawn = QSizeF(pw, ph).scaled(sheet, Qt::KeepAspectRatio);
            warn(QStringLiteral("%1: в файле нет разрешения скана, лист вписан в A4; масштаб изображения не известен.").arg(u.label));
        }
        const double w = drawn.width() * kPtPerMm, h = drawn.height() * kPtPerMm;
        const double sw = sheet.width() * kPtPerMm, sh = sheet.height() * kPtPerMm;
        // Unit square (y up) turned as the EXIF orientation asks: mirror, flip, then 90 degrees clockwise.
        QTransform m;
        if (turn.testFlag(QImageIOHandler::TransformationMirror)) m = m * QTransform(-1, 0, 0, 1, 1, 0);
        if (turn.testFlag(QImageIOHandler::TransformationFlip)) m = m * QTransform(1, 0, 0, -1, 0, 1);
        if (swapped) m = m * QTransform(0, -1, 1, 0, 0, 1);
        m = m * QTransform(w, 0, 0, h, (sw - w) / 2.0, (sh - h) / 2.0);
        QByteArray cm = "q ";
        for (double v : {m.m11(), m.m12(), m.m21(), m.m22(), m.dx(), m.dy()}) cm += pdfNumber(v) + ' ';
        PdfObj content;
        content.type = PdfObj::Stream;
        content.bytes = cm + "cm /Im0 Do Q";
        const int cId = mOut->add(content);

        PdfObj xo = dictObj(), res = dictObj(), page = dictObj();
        xo.dict.insert("Im0", refTo(xId));
        res.dict.insert("XObject", xo);
        page.dict.insert("Type", nameObj("Page"));
        page.dict.insert("Parent", refTo(mPagesRoot));
        page.dict.insert("MediaBox", arrayObj({numObj(0), numObj(0), numObj(sw), numObj(sh)}));
        page.dict.insert("Resources", res);
        page.dict.insert("Contents", refTo(cId));
        mOut->put(u.pageIds.at(i), page);
        addPageRecord(sheet.width(), sheet.height(), u.label, want + 1);
    }
    return true;
}

// ── Whole job ───────────────────────────────────────────────────────────────
bool Merger::plan(QString &err)
{
    const QJsonArray sources = mArgs.value(QStringLiteral("sources")).toArray();
    if (sources.isEmpty()) {
        err = QStringLiteral("Укажите непустой массив sources ([{file_path, page_range?, label?}]).");
        return false;
    }
    QHash<QString, int> opened;
    for (int i = 0; i < sources.size(); ++i) {
        if (AiToolCancellation::isCancelled()) {
            err = QStringLiteral("Сшивка PDF-тома остановлена пользователем.");
            return false;
        }
        const QJsonValue v = sources.at(i);
        if (!v.isString() && !v.isObject()) {
            err = QStringLiteral("Источник #%1: ожидалась строка пути или объект с file_path.").arg(i + 1);
            return false;
        }
        const QJsonObject o = v.toObject();
        Use u;
        u.path = (v.isString() ? v.toString() : o.value(QStringLiteral("file_path")).toString()).trimmed();
        u.label = o.value(QStringLiteral("label")).toString().trimmed();
        if (u.label.isEmpty()) u.label = QFileInfo(u.path).fileName();
        const QString range = o.value(QStringLiteral("page_range")).toString();
        const QFileInfo fi(u.path);
        if (u.path.isEmpty() || !fi.isFile()) {
            err = QStringLiteral("Источник #%1 не найден: %2").arg(i + 1).arg(u.path);
            return false;
        }
        QFile probe(u.path);
        const bool isPdf = fi.suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0 ||
                           (probe.open(QIODevice::ReadOnly) && probe.read(1024).contains("%PDF-"));
        probe.close();
        int total = 0;
        if (isPdf) {
            const QString key = fi.canonicalFilePath();
            if (!opened.contains(key)) {
                auto s = std::make_unique<Source>();
                s->label = u.label;
                s->number = i + 1;
                QString why;
                if (!s->file.open(u.path, why)) {
                    err = QStringLiteral("Источник #%1 (%2): не удалось открыть PDF. %3").arg(i + 1).arg(u.label, why);
                    return false;
                }
                opened.insert(key, int(mSources.size()));
                mSources.push_back(std::move(s));
            }
            u.source = opened.value(key);
            total = int(mSources.at(size_t(u.source))->file.pages().size());
        } else {
            QImageReader r(u.path);
            r.setDecideFormatFromContent(true);
            if (!r.canRead()) {
                err = QStringLiteral("Источник #%1 (%2): это не PDF и не поддерживаемое изображение (%3).")
                          .arg(i + 1).arg(u.label, r.errorString());
                return false;
            }
            total = r.supportsAnimation() ? 1 : qMax(1, r.imageCount());
        }
        if (!AiPdfMerger::parsePageRange(range, total, i + 1, u.pages0, &err)) return false;
        mUses.append(u);
    }
    return true;
}

QJsonObject Merger::run()
{
    const auto fail = [](const QString &m) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), m}};
    };
    const QString outPath = mArgs.value(QStringLiteral("output_path")).toString().trimmed();
    if (outPath.isEmpty()) return fail(QStringLiteral("Укажите output_path."));
    QString err;
    if (!plan(err)) return fail(err);

    const QString outDir = QFileInfo(outPath).absolutePath();
    QDir().mkpath(outDir);
    const QString staged = QDir(outDir).filePath(QStringLiteral(".aipdf_tmp_%1.pdf").arg(QUuid::createUuid().toString(QUuid::Id128)));
    struct Cleanup { QString path; ~Cleanup() { if (QFileInfo::exists(path)) QFile::remove(path); } } cleanup{staged};
    mOut = std::make_unique<ObjectWriter>(staged);
    if (!mOut->open()) return fail(QStringLiteral("Не удалось создать файл в каталоге %1.").arg(QDir::toNativeSeparators(outDir)));

    // Page numbers in the volume are fixed first: links and bookmarks point forward as well as back.
    mPagesRoot = mOut->alloc();
    for (Use &u : mUses) {
        u.startPage = int(mPageIds.size()) + 1;
        for (int p : std::as_const(u.pages0)) {
            const int id = mOut->alloc();
            u.pageIds.append(id);
            mPageIds.append(id);
            if (u.source < 0) continue;
            Source &s = *mSources.at(size_t(u.source));
            const PdfObj ref = s.file.pages().at(p).ref;
            if (ref.type != PdfObj::Ref) continue;
            if (!u.pageMap.contains(int(ref.num))) u.pageMap.insert(int(ref.num), id);
            if (!s.map.contains(int(ref.num))) s.map.insert(int(ref.num), id);
        }
    }
    for (auto &sp : mSources) {
        Source &s = *sp;
        for (const PageNode &pn : s.file.pages()) {
            const bool taken = pn.ref.type == PdfObj::Ref && s.map.value(int(pn.ref.num)) > 0;
            if (pn.ref.type == PdfObj::Ref && !taken) s.map.insert(int(pn.ref.num), 0);
            const PdfObj annots = s.file.get(pn.dict, "Annots");
            for (const PdfObj &a : annots.array) {
                if (a.type == PdfObj::Ref && !s.map.contains(int(a.num))) s.map.insert(int(a.num), taken ? mOut->alloc() : 0);
            }
        }
    }
    planForms();

    for (int i = 0; i < mUses.size(); ++i) {
        const Use &u = mUses.at(i);
        const bool ok = u.source >= 0 ? copyPages(u, err) : addImage(u, err);
        if (!ok) {
            if (AiToolCancellation::isCancelled()) return fail(err);
            return fail(QStringLiteral("Источник #%1 (%2): %3").arg(i + 1).arg(u.label, err));
        }
        mSourceInfo.append(QJsonObject{
            {QStringLiteral("source"), u.label},
            {QStringLiteral("type"), u.source >= 0 ? QStringLiteral("pdf") : QStringLiteral("image")},
            {QStringLiteral("lossless_vector"), u.source >= 0},
            {QStringLiteral("pages_added"), u.pages0.size()}});
    }

    PdfObj catalog = dictObj();
    catalog.dict.insert("Type", nameObj("Catalog"));
    catalog.dict.insert("Pages", refTo(mPagesRoot));
    int labels = 0;
    if (mArgs.value(QStringLiteral("add_bookmarks")).toBool(true)) {
        QList<Outline> top;
        for (const Use &u : std::as_const(mUses)) {
            if (u.pageIds.isEmpty()) continue;
            Outline o;
            o.title = textObj(u.label);
            o.dest = arrayObj({refTo(u.pageIds.first()), nameObj("Fit")});
            if (u.source >= 0) {
                Source &s = *mSources.at(size_t(u.source));
                QSet<int> seen;
                const PdfObj tree = s.file.get(s.file.resolve(s.file.trailer().value("Root")), "Outlines");
                o.kids = outlines(s, u, tree.dict.value("First"), seen, 0);
            }
            top.append(o);
        }
        labels = int(top.size());
        const int rootId = mOut->alloc();
        int first = 0, last = 0;
        const int n = writeOutlines(top, rootId, first, last);
        PdfObj root = dictObj();
        root.dict.insert("Type", nameObj("Outlines"));
        root.dict.insert("First", refTo(first));
        root.dict.insert("Last", refTo(last));
        root.dict.insert("Count", numObj(n));
        mOut->put(rootId, root);
        catalog.dict.insert("Outlines", refTo(rootId));
        catalog.dict.insert("PageMode", nameObj("UseOutlines"));
    }
    const PdfObj layers = mergedLayers();
    if (layers.type != PdfObj::Null) catalog.dict.insert("OCProperties", layers);
    const PdfObj form = mergedForm();
    if (form.type != PdfObj::Null) catalog.dict.insert("AcroForm", form);
    for (auto &sp : mSources) {
        Source &s = *sp;
        drain(s);
        const PdfObj root = s.file.resolve(s.file.trailer().value("Root"));
        QHash<QByteArray, PdfObj> files;
        QSet<int> seen;
        readNameTree(s, s.file.get(s.file.get(root, "Names"), "EmbeddedFiles"), files, seen, 0);
        const QString who = QStringLiteral("Источник #%1 (%2): ").arg(s.number).arg(s.label);
        if (!files.isEmpty()) warn(who + QStringLiteral("вложенные файлы (%1) в том не перенесены.").arg(files.size()));
        if (s.file.damaged()) warn(who + QStringLiteral("файл повреждён, таблица объектов восстановлена — сверьте его страницы с исходными."));
    }
    if (mDroppedLinks > 0) {
        warn(QStringLiteral("Убраны внутренние ссылки на страницы, не вошедшие в том или отсутствующие в источнике: %1.").arg(mDroppedLinks));
    }
    if (mSignatures > 0) {
        warn(QStringLiteral("Электронные подписи источников (%1) к тому не относятся: сохранён только их вид, подписанные файлы приложите отдельно.")
                 .arg(mSignatures));
    }

    PdfObj kids = arrayObj(), pages = dictObj(), info = dictObj();
    for (int id : std::as_const(mPageIds)) kids.array.append(refTo(id));
    pages.dict.insert("Type", nameObj("Pages"));
    pages.dict.insert("Kids", kids);
    pages.dict.insert("Count", numObj(double(mPageIds.size())));
    mOut->put(mPagesRoot, pages);
    const QString title = mArgs.value(QStringLiteral("title")).toString().trimmed();
    info.dict.insert("Title", textObj(title.isEmpty() ? QStringLiteral("Сшитый PDF-том") : title));
    info.dict.insert("Producer", textObj(QStringLiteral("AiCore")));
    const int catalogId = mOut->add(catalog);
    const int infoId = mOut->add(info);
    if (!mOut->finish(catalogId, infoId)) return fail(QStringLiteral("Не удалось записать PDF: проверьте свободное место на диске."));

    // The new file is read back before it replaces anything.
    {
        PdfFile check;
        if (!check.open(staged, err)) return fail(QStringLiteral("Проверка собранного PDF не пройдена: %1").arg(err));
        if (check.damaged() || check.pages().size() != mPageIds.size()) {
            return fail(QStringLiteral("Проверка собранного PDF не пройдена: ожидалось %1 стр., прочитано %2.")
                            .arg(mPageIds.size()).arg(check.pages().size()));
        }
        for (int i = 0; i < check.pages().size(); ++i) {
            const AiPdfPageGeometry &g = check.pages().at(i).geometry;
            const bool turned = g.rotationDegrees == 90 || g.rotationDegrees == 270;
            const double w = (turned ? g.box.height() : g.box.width()) * g.userUnit / kPtPerMm;
            const double h = (turned ? g.box.width() : g.box.height()) * g.userUnit / kPtPerMm;
            const QJsonObject want = mPages.at(i).toObject();
            if (qAbs(w - want.value(QStringLiteral("width_mm")).toDouble()) > 0.5 ||
                qAbs(h - want.value(QStringLiteral("height_mm")).toDouble()) > 0.5) {
                return fail(QStringLiteral("Проверка собранного PDF не пройдена: размер страницы %1 изменился.").arg(i + 1));
            }
        }
    }
    if (AiToolCancellation::isCancelled()) return fail(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
    if (!AiFileBoundaryPolicy::atomicReplaceFile(staged, outPath, true, &err)) return fail(err);

    const qint64 bytes = QFileInfo(outPath).size();
    QJsonObject res{
        {QStringLiteral("output_path"), QDir::toNativeSeparators(QFileInfo(outPath).absoluteFilePath())},
        {QStringLiteral("total_pages"), mPageIds.size()},
        {QStringLiteral("size_bytes"), bytes},
        {QStringLiteral("size_mb"), std::round(double(bytes) / 1048576.0 * 100.0) / 100.0},
        {QStringLiteral("lossless_vector"), true},
        {QStringLiteral("has_pdf_bookmarks"), labels > 0},
        {QStringLiteral("bookmarks_count"), labels},
        {QStringLiteral("nested_bookmarks_count"), mOutlineItems - labels},
        {QStringLiteral("heterogeneous_sizes"), mSizes.size() > 1},
        {QStringLiteral("pages"), mPages},
        {QStringLiteral("sources_merged"), mSourceInfo.size()},
        {QStringLiteral("sources"), mSourceInfo}};
    if (!mWarnings.isEmpty()) res.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(mWarnings));
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("result"), res}};
}

bool strictPositive(const QString &s, int &out)
{
    if (s.isEmpty() || !std::all_of(s.begin(), s.end(), [](QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); })) return false;
    bool ok = false;
    out = s.toInt(&ok);
    return ok && out >= 1;
}

} // namespace

QJsonObject AiPdfMerger::merge(const QJsonObject &args)
{
    return Merger(args).run();
}

bool AiPdfMerger::parsePageRange(const QString &range, int totalPages, int sourceIndex1, QList<int> &zeroBased, QString *errOut)
{
    const auto fail = [&](const QString &m) {
        if (errOut) *errOut = QStringLiteral("Источник #%1: %2").arg(sourceIndex1).arg(m);
        return false;
    };
    zeroBased.clear();
    if (totalPages <= 0) return fail(QStringLiteral("документ не содержит страниц."));
    const QString text = range.trimmed();
    if (text.isEmpty()) {
        for (int i = 0; i < totalPages; ++i) zeroBased.append(i);
        return true;
    }
    static const QRegularExpression separators(QStringLiteral("[,;]"));
    const QStringList parts = text.split(separators, Qt::SkipEmptyParts);
    for (const QString &raw : parts) {
        const QString part = raw.trimmed();
        if (part.isEmpty()) continue;
        const QStringList ends = part.split(QLatin1Char('-'));
        int a = 0, b = 0;
        if (ends.size() > 2 || !strictPositive(ends.first().trimmed(), a) || !strictPositive(ends.last().trimmed(), b)) {
            return fail(QStringLiteral("некорректный диапазон страниц '%1' в page_range='%2'.").arg(part, text));
        }
        if (a > totalPages || b > totalPages) {
            return fail(QStringLiteral("диапазон '%1' выходит за пределы документа (всего страниц: %2).").arg(part).arg(totalPages));
        }
        for (int p = a; ; p += a <= b ? 1 : -1) {
            zeroBased.append(p - 1);
            if (p == b) break;
        }
    }
    if (zeroBased.isEmpty()) return fail(QStringLiteral("page_range='%1' не содержит ни одной страницы.").arg(text));
    return true;
}
