#ifndef AIPDFOBJECTS_H
#define AIPDFOBJECTS_H

// Object level reader of PDF files shared by the vector extractor, the page reader and the merger.
// Private to src/core: not part of the public headers.

#include "AiPdfVectorExtractor.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QMap>
#include <QRectF>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>

namespace AiPdfObjects {

constexpr qsizetype kMaxStreamBytes = 256 * 1024 * 1024;

// ── PDF objects ─────────────────────────────────────────────────────────────
struct PdfObj
{
    enum Type { Null, Bool, Num, Str, Name, Array, Dict, Stream, Ref, Op };
    Type type = Null;
    double num = 0.0;            // Num, Bool, Ref (object number)
    QByteArray bytes;            // Str, Name, Op, raw Stream data; generation of a Ref
    QList<PdfObj> array;
    QHash<QByteArray, PdfObj> dict;

    bool isNum() const { return type == Num; }
    bool isName(const char *n) const { return type == Name && bytes == n; }
    bool hasDict() const { return type == Dict || type == Stream; }
};

class PdfLexer
{
public:
    explicit PdfLexer(const QByteArray &data, qsizetype pos = 0) : d(data), p(pos) {}
    qsizetype pos() const { return p; }
    void seek(qsizetype v) { p = v; }
    bool atEnd() { skipSpace(); return p >= d.size(); }

    static bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0'; }
    static bool isDelim(char c) { return std::strchr("()<>[]{}/%", c) != nullptr && c != '\0'; }

    void skipSpace()
    {
        while (p < d.size()) {
            if (isSpace(d.at(p))) {
                ++p;
            } else if (d.at(p) == '%') {
                while (p < d.size() && d.at(p) != '\n' && d.at(p) != '\r') ++p;
            } else {
                break;
            }
        }
    }

    /// Reads one object. `refs` enables "N G R" (never valid inside a content stream).
    PdfObj next(bool refs, int depth = 0)
    {
        PdfObj o;
        skipSpace();
        if (p >= d.size() || depth > 64) return o;
        const char c = d.at(p);
        if (c == '/') return name();
        if (c == '(') return literal();
        if (c == '<') {
            if (p + 1 < d.size() && d.at(p + 1) == '<') {
                p += 2;
                o.type = PdfObj::Dict;
                while (true) {
                    skipSpace();
                    if (p >= d.size()) break;
                    if (d.at(p) == '>') { p = qMin(p + 2, d.size()); break; }
                    if (d.at(p) != '/') { const qsizetype before = p; next(refs, depth + 1); if (p == before) ++p; continue; }
                    const QByteArray key = name().bytes;
                    skipSpace();
                    if (p < d.size() && d.at(p) == '>') { o.dict.insert(key, PdfObj()); continue; }
                    o.dict.insert(key, next(refs, depth + 1));
                }
                return o;
            }
            return hex();
        }
        if (c == '[') {
            ++p;
            o.type = PdfObj::Array;
            while (true) {
                skipSpace();
                if (p >= d.size()) break;
                if (d.at(p) == ']') { ++p; break; }
                const qsizetype before = p;
                o.array.append(next(refs, depth + 1));
                if (p == before) ++p;
            }
            return o;
        }
        if (c == ')' || c == '>' || c == ']' || c == '{' || c == '}') {
            ++p;
            o.type = PdfObj::Op;
            o.bytes = QByteArray(1, c);
            return o;
        }
        const qsizetype start = p;
        while (p < d.size() && !isSpace(d.at(p)) && !isDelim(d.at(p))) ++p;
        const QByteArray tok = d.mid(start, p - start);
        double v = 0.0;
        if (number(tok, v)) {
            o.type = PdfObj::Num;
            o.num = v;
            if (refs && v >= 0 && v == std::floor(v)) {
                const qsizetype save = p;
                skipSpace();
                const qsizetype g = p;
                while (p < d.size() && d.at(p) >= '0' && d.at(p) <= '9') ++p;
                if (p > g) {
                    const QByteArray generation = d.mid(g, p - g);
                    skipSpace();
                    if (p < d.size() && d.at(p) == 'R' && (p + 1 >= d.size() || isSpace(d.at(p + 1)) || isDelim(d.at(p + 1)))) {
                        ++p;
                        o.type = PdfObj::Ref;
                        o.bytes = generation;
                        return o;
                    }
                }
                p = save;
            }
            return o;
        }
        if (tok == "true" || tok == "false") {
            o.type = PdfObj::Bool;
            o.num = tok == "true" ? 1.0 : 0.0;
        } else if (tok != "null") {
            o.type = PdfObj::Op;
            o.bytes = tok;
        }
        return o;
    }

private:
    static bool number(const QByteArray &t, double &v)
    {
        if (t.isEmpty()) return false;
        qsizetype i = 0;
        double sign = 1.0;
        while (i < t.size() && (t.at(i) == '+' || t.at(i) == '-')) { if (t.at(i) == '-') sign = -1.0; ++i; }
        double r = 0.0, frac = 0.1;
        bool dot = false, any = false;
        for (; i < t.size(); ++i) {
            const char c = t.at(i);
            if (c >= '0' && c <= '9') {
                any = true;
                if (dot) { r += (c - '0') * frac; frac *= 0.1; } else { r = r * 10.0 + (c - '0'); }
            } else if (c == '.' && !dot) {
                dot = true;
            } else if (c == '-' && any) {
                break; // "12.3-4" written by broken producers
            } else {
                return false;
            }
        }
        v = sign * r;
        return any || dot;
    }
    static int hexVal(char c)
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    PdfObj name()
    {
        PdfObj o;
        o.type = PdfObj::Name;
        ++p;
        while (p < d.size() && !isSpace(d.at(p)) && !isDelim(d.at(p))) {
            if (d.at(p) == '#' && p + 2 < d.size() && hexVal(d.at(p + 1)) >= 0 && hexVal(d.at(p + 2)) >= 0) {
                o.bytes.append(char(hexVal(d.at(p + 1)) * 16 + hexVal(d.at(p + 2))));
                p += 3;
            } else {
                o.bytes.append(d.at(p++));
            }
        }
        return o;
    }
    PdfObj hex()
    {
        PdfObj o;
        o.type = PdfObj::Str;
        ++p;
        int hi = -1;
        while (p < d.size() && d.at(p) != '>') {
            const int v = hexVal(d.at(p++));
            if (v < 0) continue;
            if (hi < 0) { hi = v; } else { o.bytes.append(char(hi * 16 + v)); hi = -1; }
        }
        if (hi >= 0) o.bytes.append(char(hi * 16));
        ++p;
        return o;
    }
    PdfObj literal()
    {
        PdfObj o;
        o.type = PdfObj::Str;
        ++p;
        int depth = 1;
        while (p < d.size()) {
            char c = d.at(p++);
            if (c == '(') ++depth;
            else if (c == ')' && --depth == 0) break;
            else if (c == '\\' && p < d.size()) {
                c = d.at(p++);
                switch (c) {
                case 'n': c = '\n'; break;
                case 'r': c = '\r'; break;
                case 't': c = '\t'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case '\r': if (p < d.size() && d.at(p) == '\n') ++p; continue;
                case '\n': continue;
                default:
                    if (c >= '0' && c <= '7') {
                        int v = c - '0';
                        for (int k = 0; k < 2 && p < d.size() && d.at(p) >= '0' && d.at(p) <= '7'; ++k) v = v * 8 + (d.at(p++) - '0');
                        c = char(v & 0xFF);
                    }
                }
            }
            o.bytes.append(c);
        }
        return o;
    }

    const QByteArray &d;
    qsizetype p;
};

// ── Stream filters ──────────────────────────────────────────────────────────
/// Size of a zlib stream when unpacked, counted without storing it; stops above `limit`.
inline qsizetype unpackedSize(const QByteArray &in, qsizetype limit)
{
    struct Codes { quint16 count[16] = {}; quint16 symbol[288] = {}; };
    qsizetype pos = 2, total = 0;
    quint32 buffer = 0;
    int have = 0;
    bool ended = false;
    auto bits = [&](int n) -> int {
        while (have < n) {
            if (pos >= in.size()) { ended = true; return 0; }
            buffer |= quint32(quint8(in.at(pos++))) << have;
            have += 8;
        }
        const int v = int(buffer & ((1u << n) - 1));
        buffer >>= n;
        have -= n;
        return v;
    };
    auto build = [](Codes &c, const quint8 *lengths, int n) {
        c = Codes();
        for (int i = 0; i < n; ++i) ++c.count[lengths[i]];
        c.count[0] = 0;
        quint16 at[16] = {};
        for (int i = 1; i < 15; ++i) at[i + 1] = quint16(at[i] + c.count[i]);
        for (int i = 0; i < n; ++i) if (lengths[i]) c.symbol[at[lengths[i]]++] = quint16(i);
    };
    auto decode = [&](const Codes &c) -> int {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= bits(1);
            if (ended) return -1;
            const int count = c.count[len];
            if (code - count < first) return c.symbol[index + (code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    };
    static const int lenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int lenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    for (bool last = false; !last && !ended && total <= limit;) {
        last = bits(1) == 1;
        const int type = bits(2);
        if (type == 0) {
            have = 0;
            buffer = 0;
            if (pos + 4 > in.size()) break;
            const int n = quint8(in.at(pos)) | (quint8(in.at(pos + 1)) << 8);
            pos += 4 + n;
            total += n;
            continue;
        }
        if (type == 3) break;
        quint8 lengths[320] = {};
        int nLit = 288, nDist = 30;
        if (type == 1) {
            for (int i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : (i < 256 ? 9 : (i < 280 ? 7 : 8));
            for (int i = 0; i < 30; ++i) lengths[288 + i] = 5;
        } else {
            static const int order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            nLit = bits(5) + 257;
            nDist = bits(5) + 1;
            const int nCode = bits(4) + 4;
            quint8 small[19] = {};
            for (int i = 0; i < nCode; ++i) small[order[i]] = quint8(bits(3));
            Codes codes;
            build(codes, small, 19);
            for (int i = 0; i < nLit + nDist;) {
                const int s = decode(codes);
                if (s < 0) return total;
                if (s < 16) { lengths[i++] = quint8(s); continue; }
                const quint8 prev = s == 16 && i > 0 ? lengths[i - 1] : quint8(0);
                for (int k = s == 16 ? 3 + bits(2) : (s == 17 ? 3 + bits(3) : 11 + bits(7)); k > 0 && i < nLit + nDist; --k) lengths[i++] = prev;
            }
        }
        if (nLit > 288) break;
        Codes lit, dist;
        build(lit, lengths, nLit);
        build(dist, lengths + nLit, nDist);
        while (total <= limit) {
            const int s = decode(lit);
            if (s < 0) return total;
            if (s < 256) { ++total; continue; }
            if (s == 256) break;
            if (s > 285) return total;
            total += lenBase[s - 257] + bits(lenExtra[s - 257]);
            const int d = decode(dist);
            if (d < 0 || d > 29) return total;
            bits(d < 4 ? 0 : d / 2 - 1);
        }
    }
    return total;
}

inline QByteArray inflate(const QByteArray &in, bool *tooLarge = nullptr)
{
    if (in.isEmpty()) return {};
    // Deflate packs at most 1032 to 1, so only long streams have to be measured.
    if (in.size() > kMaxStreamBytes / 1032 && unpackedSize(in, kMaxStreamBytes) > kMaxStreamBytes) {
        if (tooLarge) *tooLarge = true;
        return {};
    }
    const quint32 guess = quint32(qBound<qsizetype>(4096, in.size() * 6, kMaxStreamBytes / 4));
    QByteArray framed(4, '\0');
    for (int i = 0; i < 4; ++i) framed[i] = char((guess >> (24 - 8 * i)) & 0xFF);
    framed += in;
    return qUncompress(framed);
}

inline QByteArray lzwDecode(const QByteArray &in, bool earlyChange)
{
    QByteArray out;
    QList<QByteArray> table;
    auto reset = [&]() {
        table.clear();
        for (int i = 0; i < 256; ++i) table.append(QByteArray(1, char(i)));
        table.append(QByteArray());
        table.append(QByteArray());
    };
    reset();
    int bits = 9, nbuf = 0;
    quint32 buf = 0;
    QByteArray prev;
    for (qsizetype i = 0; i < in.size();) {
        while (nbuf < bits && i < in.size()) { buf = (buf << 8) | quint8(in.at(i++)); nbuf += 8; }
        while (nbuf >= bits) {
            const int code = int((buf >> (nbuf - bits)) & ((1u << bits) - 1));
            nbuf -= bits;
            if (code == 257) return out;
            if (code == 256) { reset(); bits = 9; prev.clear(); continue; }
            QByteArray cur;
            if (code < table.size()) cur = table.at(code);
            else if (!prev.isEmpty()) cur = prev + prev.at(0);
            else return out;
            out += cur;
            if (out.size() > kMaxStreamBytes) return out;
            if (!prev.isEmpty() && table.size() < 4096) table.append(prev + cur.at(0));
            prev = cur;
            const int n = int(table.size()) + (earlyChange ? 1 : 0);
            bits = n > 2048 ? 12 : n > 1024 ? 11 : n > 512 ? 10 : 9;
        }
    }
    return out;
}

inline QByteArray ascii85(const QByteArray &in)
{
    QByteArray out;
    quint32 v = 0;
    int n = 0;
    for (char c : in) {
        if (PdfLexer::isSpace(c)) continue;
        if (c == '~') break;
        if (c == 'z' && n == 0) { out.append(4, '\0'); continue; }
        if (c < '!' || c > 'u') continue;
        v = v * 85 + quint32(c - '!');
        if (++n == 5) {
            for (int k = 3; k >= 0; --k) out.append(char((v >> (8 * k)) & 0xFF));
            v = 0;
            n = 0;
        }
    }
    if (n > 1) {
        for (int k = n; k < 5; ++k) v = v * 85 + 84;
        for (int k = 3; k > 4 - n; --k) out.append(char((v >> (8 * k)) & 0xFF));
    }
    return out;
}

inline QByteArray undoPredictor(const QByteArray &in, int predictor, int colors, int bpc, int columns)
{
    if (predictor < 2) return in;
    colors = qBound(1, colors, 32);
    bpc = qBound(1, bpc, 16);
    columns = qBound(1, columns, 1 << 24);
    const qsizetype bpp = qMax(1, colors * bpc / 8);
    const qsizetype rowLen = (qsizetype(colors) * bpc * columns + 7) / 8;
    QByteArray out;
    if (predictor == 2) {
        out = in;
        if (bpc != 8) return out;
        for (qsizetype r = 0; r + rowLen <= out.size(); r += rowLen) {
            for (qsizetype i = bpp; i < rowLen; ++i) out[r + i] = char(quint8(out.at(r + i)) + quint8(out.at(r + i - bpp)));
        }
        return out;
    }
    QByteArray prev(rowLen, '\0');
    for (qsizetype r = 0; r < in.size(); r += rowLen + 1) {
        const int type = quint8(in.at(r));
        QByteArray row = in.mid(r + 1, rowLen);
        if (row.size() < rowLen) row.append(rowLen - row.size(), '\0');
        for (qsizetype i = 0; i < rowLen; ++i) {
            const int a = i >= bpp ? quint8(row.at(i - bpp)) : 0;
            const int b = quint8(prev.at(i));
            const int c = i >= bpp ? quint8(prev.at(i - bpp)) : 0;
            int add = 0;
            if (type == 1) add = a;
            else if (type == 2) add = b;
            else if (type == 3) add = (a + b) / 2;
            else if (type == 4) {
                const int q = a + b - c, pa = qAbs(q - a), pb = qAbs(q - b), pc = qAbs(q - c);
                add = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
            }
            row[i] = char(quint8(row.at(i)) + add);
        }
        out += row;
        prev = row;
    }
    return out;
}

// ── File structure ──────────────────────────────────────────────────────────
struct PageNode
{
    PdfObj dict;
    PdfObj resources;
    PdfObj ref;                  // The page object itself
    AiPdfPageGeometry geometry;
};

class PdfFile
{
public:
    bool open(const QString &path, QString &err)
    {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            err = QStringLiteral("Не удалось прочитать PDF-файл: %1").arg(path);
            return false;
        }
        return openData(f.readAll(), QFileInfo(path).fileName(), err);
    }

    bool openData(const QByteArray &data, const QString &name, QString &err)
    {
        mData = data;
        if (mData.left(1024).indexOf("%PDF-") < 0) {
            err = QStringLiteral("Файл не является PDF: %1").arg(name);
            return false;
        }
        const qsizetype sx = mData.lastIndexOf("startxref");
        if (sx >= 0) {
            PdfLexer lx(mData, sx + 9);
            const PdfObj off = lx.next(false);
            if (off.isNum()) {
                mStartXref = qsizetype(off.num);
                readXrefChain(mStartXref);
            }
        }
        if (mTrailer.contains("Encrypt")) {
            err = QStringLiteral("PDF зашифрован: снимите защиту в программе, создавшей файл, и повторите операцию.");
            return false;
        }
        collectPages();
        if (mPages.isEmpty()) {
            mDamaged = true;
            rebuildByScan();
            collectPages();
        }
        if (mTrailer.contains("Encrypt")) {
            err = QStringLiteral("PDF зашифрован: снимите защиту в программе, создавшей файл, и повторите операцию.");
            return false;
        }
        if (mPages.isEmpty()) {
            err = QStringLiteral("Не удалось разобрать структуру страниц PDF.");
            return false;
        }
        return true;
    }

    const QList<PageNode> &pages() const { return mPages; }
    /// The object table was rebuilt, or an object it lists could not be read.
    bool damaged() const { return mDamaged; }
    /// The last decoded stream was refused because of its size.
    bool tooLarge() const { return mTooLarge; }
    /// A node of the page tree is its own ancestor.
    bool cyclicPages() const { return mCyclicPages; }

    const QByteArray &data() const { return mData; }
    const QHash<QByteArray, PdfObj> &trailer() const { return mTrailer; }
    qsizetype startXref() const { return mStartXref; }
    bool hasClassicXref() const
    {
        PdfLexer lx(mData, qBound<qsizetype>(0, mStartXref, mData.size()));
        lx.skipSpace();
        return mData.mid(lx.pos(), 4) == "xref";
    }
    int nextFreeId() const
    {
        const int size = int(mTrailer.value("Size").num);
        return qMax(size, mXref.isEmpty() ? 1 : mXref.lastKey() + 1);
    }

    PdfObj resolve(const PdfObj &o, int depth = 0)
    {
        if (o.type != PdfObj::Ref || depth > 16) return o;
        return resolve(object(int(o.num)), depth + 1);
    }
    PdfObj get(const PdfObj &container, const char *key)
    {
        return container.hasDict() ? resolve(container.dict.value(key)) : PdfObj();
    }
    double num(const PdfObj &container, const char *key, double def)
    {
        const PdfObj v = get(container, key);
        return v.isNum() ? v.num : def;
    }

    /// Decoded stream data; `ok` turns false for image codecs and damaged data.
    QByteArray decode(const PdfObj &stream, bool *ok = nullptr)
    {
        if (ok) *ok = true;
        mTooLarge = false;
        QByteArray data = stream.bytes;
        QList<PdfObj> filters, parms;
        const PdfObj f = get(stream, "Filter"), dp = get(stream, "DecodeParms");
        if (f.type == PdfObj::Name) { filters.append(f); parms.append(dp); }
        for (int i = 0; i < f.array.size(); ++i) {
            filters.append(resolve(f.array.at(i)));
            parms.append(i < dp.array.size() ? resolve(dp.array.at(i)) : PdfObj());
        }
        for (int i = 0; i < filters.size(); ++i) {
            const QByteArray n = filters.at(i).bytes;
            const PdfObj &pr = parms.at(i);
            const bool had = !data.isEmpty();
            if (n == "FlateDecode" || n == "Fl") data = inflate(data, &mTooLarge);
            else if (n == "LZWDecode" || n == "LZW") data = lzwDecode(data, num(pr, "EarlyChange", 1) != 0);
            else if (n == "ASCII85Decode" || n == "A85") data = ascii85(data);
            else if (n == "ASCIIHexDecode" || n == "AHx") data = QByteArray::fromHex(data.left(data.indexOf('>') < 0 ? data.size() : data.indexOf('>')));
            else if (n == "Crypt") continue;
            else { if (ok) *ok = false; return {}; }
            if (had && data.isEmpty()) { if (ok) *ok = false; return {}; }
            if (n.startsWith("Fl") || n.startsWith("LZW")) {
                data = undoPredictor(data, int(num(pr, "Predictor", 1)), int(num(pr, "Colors", 1)),
                                     int(num(pr, "BitsPerComponent", 8)), int(num(pr, "Columns", 1)));
            }
        }
        return data;
    }

private:
    struct Entry { qsizetype offset = -1; int objStm = 0; int index = 0; };

    PdfObj object(int id)
    {
        const auto cached = mCache.constFind(id);
        if (cached != mCache.constEnd()) return *cached;
        if (mLoading.contains(id)) return {};
        mLoading.insert(id);
        PdfObj o;
        const Entry e = mXref.value(id);
        if (e.objStm > 0) {
            const PdfObj st = object(e.objStm);
            if (!mObjStmData.contains(e.objStm)) mObjStmData.insert(e.objStm, decode(st));
            const QByteArray &data = mObjStmData[e.objStm];
            PdfLexer lx(data);
            const int n = int(num(st, "N", 0));
            const qsizetype first = qsizetype(num(st, "First", 0));
            for (int i = 0; i < n; ++i) {
                const PdfObj a = lx.next(false), b = lx.next(false);
                if (!a.isNum() || !b.isNum()) break;
                if (int(a.num) != id) continue;
                PdfLexer body(data, first + qsizetype(b.num));
                o = body.next(true);
                break;
            }
        } else if (e.offset >= 0) {
            o = parseIndirect(e.offset, id);
            mDamaged = mDamaged || o.type == PdfObj::Null;
        }
        mLoading.remove(id);
        mCache.insert(id, o);
        return o;
    }

    PdfObj parseIndirect(qsizetype offset, int expectId)
    {
        if (offset < 0 || offset >= mData.size()) return {};
        PdfLexer lx(mData, offset);
        const PdfObj id = lx.next(false), gen = lx.next(false), kw = lx.next(false);
        if (!id.isNum() || !gen.isNum() || kw.bytes != "obj" || (expectId >= 0 && int(id.num) != expectId)) return {};
        PdfObj o = lx.next(true);
        if (o.type != PdfObj::Dict) return o;
        lx.skipSpace();
        qsizetype p = lx.pos();
        if (mData.mid(p, 6) != "stream") return o;
        p += 6;
        if (p < mData.size() && mData.at(p) == '\r') ++p;
        if (p < mData.size() && mData.at(p) == '\n') ++p;
        o.type = PdfObj::Stream;
        const PdfObj len = resolve(o.dict.value("Length"));
        qsizetype n = len.isNum() ? qsizetype(len.num) : -1;
        // /Length is wrong often enough to be checked against the keyword that must follow.
        bool good = n >= 0 && p + n <= mData.size();
        if (good) {
            PdfLexer tail(mData, p + n);
            tail.skipSpace();
            good = mData.mid(tail.pos(), 9) == "endstream";
        }
        if (!good) {
            const qsizetype e = mData.indexOf("endstream", p);
            mDamaged = mDamaged || e < 0;
            n = (e < 0 ? mData.size() : e) - p;
        }
        o.bytes = mData.mid(p, n);
        return o;
    }

    void readXrefChain(qsizetype offset)
    {
        QSet<qsizetype> seen;
        QList<qsizetype> queue{offset};
        while (!queue.isEmpty() && seen.size() < 1024) {
            const qsizetype off = queue.takeFirst();
            if (off < 0 || off >= mData.size() || seen.contains(off)) continue;
            seen.insert(off);
            PdfLexer lx(mData, off);
            lx.skipSpace();
            PdfObj trailer;
            if (mData.mid(lx.pos(), 4) == "xref") {
                lx.seek(lx.pos() + 4);
                while (true) {
                    const PdfObj a = lx.next(false);
                    if (!a.isNum()) {
                        if (a.bytes == "trailer") trailer = lx.next(true);
                        break;
                    }
                    const PdfObj cnt = lx.next(false);
                    for (int i = 0; i < int(cnt.num); ++i) {
                        const PdfObj o = lx.next(false), g = lx.next(false), k = lx.next(false);
                        if (!o.isNum() || !g.isNum() || k.type != PdfObj::Op) break;
                        const int id = int(a.num) + i;
                        if (k.bytes == "n" && !mXref.contains(id)) mXref.insert(id, Entry{qsizetype(o.num), 0, 0});
                        else if (k.bytes == "f" && !mXref.contains(id)) mXref.insert(id, Entry{});
                    }
                }
            } else {
                const PdfObj st = parseIndirect(lx.pos(), -1);
                if (st.type != PdfObj::Stream) continue;
                trailer = st;
                trailer.type = PdfObj::Dict;
                readXrefStream(st);
            }
            for (auto it = trailer.dict.constBegin(); it != trailer.dict.constEnd(); ++it) {
                if (!mTrailer.contains(it.key())) mTrailer.insert(it.key(), it.value());
            }
            if (trailer.dict.value("XRefStm").isNum()) queue.append(qsizetype(trailer.dict.value("XRefStm").num));
            if (trailer.dict.value("Prev").isNum()) queue.append(qsizetype(trailer.dict.value("Prev").num));
        }
    }

    void readXrefStream(const PdfObj &st)
    {
        const QByteArray data = decode(st);
        const PdfObj w = st.dict.value("W");
        if (w.array.size() < 3) return;
        int wd[3];
        for (int i = 0; i < 3; ++i) wd[i] = qBound(0, int(w.array.at(i).num), 8);
        const int rec = wd[0] + wd[1] + wd[2];
        if (rec <= 0) return;
        QList<PdfObj> index = st.dict.value("Index").array;
        if (index.size() < 2) {
            PdfObj z, s;
            z.type = s.type = PdfObj::Num;
            s.num = st.dict.value("Size").num;
            index = {z, s};
        }
        qsizetype p = 0;
        for (int k = 0; k + 1 < index.size(); k += 2) {
            for (int i = 0; i < int(index.at(k + 1).num) && p + rec <= data.size(); ++i) {
                quint64 v[3] = {wd[0] ? 0u : 1u, 0, 0};
                for (int c = 0; c < 3; ++c) {
                    for (int b = 0; b < wd[c]; ++b) v[c] = (v[c] << 8) | quint8(data.at(p++));
                }
                const int id = int(index.at(k).num) + i;
                if (mXref.contains(id)) continue;
                if (v[0] == 1) mXref.insert(id, Entry{qsizetype(v[1]), 0, 0});
                else if (v[0] == 2) mXref.insert(id, Entry{-1, int(v[1]), int(v[2])});
                else mXref.insert(id, Entry{});
            }
        }
    }

    /// Recovery for files whose cross-reference table is missing or damaged.
    void rebuildByScan()
    {
        mXref.clear();
        mCache.clear();
        mObjStmData.clear();
        static const QRegularExpression re(QStringLiteral("(?:^|[\\r\\n\\s])(\\d{1,8})\\s+\\d{1,5}\\s+obj\\b"));
        auto it = re.globalMatch(QString::fromLatin1(mData));
        QList<int> streams;
        while (it.hasNext()) {
            const auto m = it.next();
            mXref.insert(m.captured(1).toInt(), Entry{m.capturedStart(1), 0, 0});
        }
        const QList<int> ids = mXref.keys();
        for (int id : ids) {
            const PdfObj o = object(id);
            const PdfObj type = o.dict.value("Type");
            if (type.isName("Catalog")) {
                PdfObj r;
                r.type = PdfObj::Ref;
                r.num = id;
                mTrailer.insert("Root", r);
            } else if (type.isName("ObjStm")) {
                streams.append(id);
            } else if (type.isName("XRef") && o.dict.contains("Encrypt")) {
                mTrailer.insert("Encrypt", o.dict.value("Encrypt"));
            }
        }
        for (int sid : streams) {
            const PdfObj st = object(sid);
            const QByteArray data = decode(st);
            PdfLexer lx(data);
            for (int i = 0; i < int(num(st, "N", 0)); ++i) {
                const PdfObj a = lx.next(false);
                lx.next(false);
                if (a.isNum() && !mXref.contains(int(a.num))) mXref.insert(int(a.num), Entry{-1, sid, i});
            }
        }
        if (!mTrailer.contains("Root")) {
            for (auto e = mXref.constBegin(); e != mXref.constEnd(); ++e) {
                if (object(e.key()).dict.value("Type").isName("Catalog")) {
                    PdfObj r;
                    r.type = PdfObj::Ref;
                    r.num = e.key();
                    mTrailer.insert("Root", r);
                    break;
                }
            }
        }
        mCache.clear();
    }

    QRectF rectOf(const PdfObj &o)
    {
        if (o.array.size() < 4) return {};
        double v[4];
        for (int i = 0; i < 4; ++i) v[i] = resolve(o.array.at(i)).num;
        return QRectF(QPointF(qMin(v[0], v[2]), qMin(v[1], v[3])), QPointF(qMax(v[0], v[2]), qMax(v[1], v[3])));
    }

    void collectPages()
    {
        mPages.clear();
        PageNode root;
        root.geometry.box = QRectF(0, 0, 612, 792);
        QSet<int> seen;
        const PdfObj pages = resolve(mTrailer.value("Root")).dict.value("Pages");
        mWalkPath = {pages.type == PdfObj::Ref ? int(pages.num) : -1};
        walk(resolve(pages), root, QRectF(), seen, 0);
    }

    void walk(const PdfObj &node, PageNode inherited, QRectF media, QSet<int> &seen, int depth)
    {
        if (!node.hasDict() || depth > 60 || mPages.size() > 100000) return;
        if (node.dict.contains("Resources")) inherited.resources = get(node, "Resources");
        if (node.dict.contains("MediaBox")) { media = rectOf(get(node, "MediaBox")); inherited.geometry.box = media; }
        if (node.dict.contains("CropBox")) {
            const QRectF crop = rectOf(get(node, "CropBox"));
            const QRectF cut = media.isEmpty() ? crop : crop.intersected(media);
            if (!cut.isEmpty()) inherited.geometry.box = cut;
        }
        if (node.dict.contains("Rotate")) inherited.geometry.rotationDegrees = ((int(num(node, "Rotate", 0)) % 360) + 360) % 360;
        if (node.dict.contains("Kids")) {
            const PdfObj kids = get(node, "Kids");
            for (const PdfObj &k : kids.array) {
                if (k.type == PdfObj::Ref) {
                    if (mWalkPath.contains(int(k.num))) { mCyclicPages = true; continue; }
                    if (seen.contains(int(k.num))) continue;
                    seen.insert(int(k.num));
                }
                inherited.ref = k;
                mWalkPath.append(k.type == PdfObj::Ref ? int(k.num) : -1);
                walk(resolve(k), inherited, media, seen, depth + 1);
                mWalkPath.removeLast();
            }
            return;
        }
        inherited.geometry.userUnit = qMax(0.0001, num(node, "UserUnit", 1.0));
        inherited.dict = node;
        mPages.append(inherited);
    }

    QByteArray mData;
    QMap<int, Entry> mXref;
    QHash<QByteArray, PdfObj> mTrailer;
    QHash<int, PdfObj> mCache;
    QHash<int, QByteArray> mObjStmData;
    QSet<int> mLoading;
    QList<PageNode> mPages;
    qsizetype mStartXref = 0;
    bool mDamaged = false;
    bool mTooLarge = false;
    bool mCyclicPages = false;
    QList<int> mWalkPath;
};

inline QByteArray pdfNumber(double v)
{
    if (v == std::floor(v) && std::fabs(v) < 1e15) return QByteArray::number(qint64(v));
    QByteArray s = QByteArray::number(v, 'f', 6);
    while (s.endsWith('0')) s.chop(1);
    if (s.endsWith('.')) s.chop(1);
    return s;
}

/// Everything except streams, which are only ever written by reference.
inline QByteArray serialize(const PdfObj &o)
{
    switch (o.type) {
    case PdfObj::Bool: return o.num != 0.0 ? "true" : "false";
    case PdfObj::Num: return pdfNumber(o.num);
    case PdfObj::Str: {
        const bool plain = std::all_of(o.bytes.constBegin(), o.bytes.constEnd(), [](char c) { return c >= 32 && c < 127; });
        if (!plain) return '<' + o.bytes.toHex() + '>';
        QByteArray s("(");
        for (char c : o.bytes) {
            if (c == '(' || c == ')' || c == '\\') s += '\\';
            s += c;
        }
        return s + ')';
    }
    case PdfObj::Ref: return QByteArray::number(int(o.num)) + ' ' + (o.bytes.isEmpty() ? QByteArray("0") : o.bytes) + " R";
    case PdfObj::Name: {
        QByteArray s("/");
        for (char c : o.bytes) {
            if (uchar(c) <= 32 || uchar(c) >= 127 || c == '#' || PdfLexer::isDelim(c)) s += '#' + QByteArray(1, c).toHex();
            else s += c;
        }
        return s;
    }
    case PdfObj::Array: {
        QByteArray s("[");
        for (const PdfObj &a : o.array) s += serialize(a) + ' ';
        return s + ']';
    }
    case PdfObj::Dict:
    case PdfObj::Stream: {
        QByteArray s("<< ");
        QList<QByteArray> keys = o.dict.keys();
        std::sort(keys.begin(), keys.end());
        for (const QByteArray &k : keys) {
            PdfObj name;
            name.type = PdfObj::Name;
            name.bytes = k;
            s += serialize(name) + ' ' + serialize(o.dict.value(k)) + ' ';
        }
        return s + ">>";
    }
    default: return "null";
    }
}

inline PdfObj refTo(int id)
{
    PdfObj r;
    r.type = PdfObj::Ref;
    r.num = id;
    return r;
}

} // namespace AiPdfObjects

#endif // AIPDFOBJECTS_H
