#include "AiOoxmlArchive.h"
#include "AiCadOfficeEngine.h"
#include "AiToolCancellation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringConverter>

#include <algorithm>
#include <array>
#include <cstring>

namespace {

thread_local bool g_hasScopedLimits = false;
thread_local AiOoxmlLimits g_scopedLimits;

quint16 readLe16(const char *p)
{
    const auto *u = reinterpret_cast<const unsigned char *>(p);
    return static_cast<quint16>(u[0]) | (static_cast<quint16>(u[1]) << 8);
}

quint32 readLe32(const char *p)
{
    const auto *u = reinterpret_cast<const unsigned char *>(p);
    return static_cast<quint32>(u[0])
           | (static_cast<quint32>(u[1]) << 8)
           | (static_cast<quint32>(u[2]) << 16)
           | (static_cast<quint32>(u[3]) << 24);
}

quint64 readLe64(const char *p)
{
    const quint64 lo = readLe32(p);
    const quint64 hi = readLe32(p + 4);
    return lo | (hi << 32);
}

quint32 updateCrc32(quint32 crc, const char *data, qsizetype len)
{
    static const std::array<quint32, 256> table = []() {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();

    quint32 c = crc ^ 0xFFFFFFFFu;
    for (qsizetype i = 0; i < len; ++i) {
        c = table[(c ^ static_cast<unsigned char>(data[i])) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

QString decodeZipEntryName(const QByteArray &rawBytes, quint16 gpbf)
{
    if (gpbf & 0x0800u) {
        return QString::fromUtf8(rawBytes);
    }
    // Check if valid UTF-8 even without GPBF bit 11 (common in ZIP generators)
    QStringDecoder utf8Decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    const QString decoded = utf8Decoder.decode(rawBytes);
    if (!utf8Decoder.hasError()) {
        return decoded;
    }
    return QString::fromLocal8Bit(rawBytes);
}

class ChunkedBitReader
{
public:
    ChunkedBitReader(QFile &file,
                     qint64 compSize,
                     const QElapsedTimer &elapsed,
                     int maxDurationMs,
                     QString *errOut,
                     AiOoxmlErrorCode *codeOut)
        : m_file(file)
        , m_remainingInFile(compSize)
        , m_elapsed(elapsed)
        , m_maxDurationMs(maxDurationMs)
        , m_errOut(errOut)
        , m_codeOut(codeOut)
    {}

    qint64 bytesConsumed() const
    {
        const qint64 unreadInChunk = m_chunk.size() - m_chunkPos;
        const qint64 fullBytesInBitBuf = m_bitCount / 8;
        return qMax<qint64>(0, m_bytesReadFromFile - unreadInChunk - fullBytesInBitBuf);
    }

    bool peekBits(int n, quint32 &outVal)
    {
        if (!ensureBits(n)) return false;
        outVal = static_cast<quint32>(m_bitBuf & ((1ULL << n) - 1ULL));
        return true;
    }

    void consumeBits(int n)
    {
        m_bitBuf >>= n;
        m_bitCount -= n;
    }

    bool readBits(int n, quint32 &outVal)
    {
        if (n == 0) {
            outVal = 0;
            return true;
        }
        if (!ensureBits(n)) return false;
        outVal = static_cast<quint32>(m_bitBuf & ((1ULL << n) - 1ULL));
        consumeBits(n);
        return true;
    }

    bool readBit(int &outBit)
    {
        if (m_bitCount < 1 && !refillChunk()) {
            return false;
        }
        outBit = static_cast<int>(m_bitBuf & 1ULL);
        m_bitBuf >>= 1;
        --m_bitCount;
        return true;
    }

    void alignToByte()
    {
        const int discard = m_bitCount & 7;
        m_bitBuf >>= discard;
        m_bitCount -= discard;
    }

    bool readAlignedBytes(int count, QByteArray &dst)
    {
        dst.clear();
        dst.reserve(count);
        while (count > 0 && m_bitCount >= 8) {
            dst.append(static_cast<char>(m_bitBuf & 0xFFu));
            m_bitBuf >>= 8;
            m_bitCount -= 8;
            --count;
        }
        while (count > 0) {
            if (m_chunkPos >= m_chunk.size()) {
                if (!loadNextChunk()) return false;
            }
            const int take = qMin<int>(count, static_cast<int>(m_chunk.size() - m_chunkPos));
            dst.append(m_chunk.constData() + m_chunkPos, take);
            m_chunkPos += take;
            count -= take;
        }
        return true;
    }

private:
    bool ensureBits(int n)
    {
        while (m_bitCount < n) {
            const int before = m_bitCount;
            if (!refillChunk()) return false;
            if (m_bitCount == before) return loadNextChunk(); // the data ended inside a code: reports the error
        }
        return true;
    }

    bool loadNextChunk()
    {
        if (AiToolCancellation::isCancelled()) {
            if (m_errOut) *m_errOut = QStringLiteral("Чтение документа остановлено пользователем.");
            if (m_codeOut) *m_codeOut = AiOoxmlErrorCode::Cancelled;
            return false;
        }
        if (m_maxDurationMs >= 0 && m_elapsed.elapsed() > m_maxDurationMs) {
            if (m_errOut) *m_errOut = QStringLiteral("Превышен лимит времени чтения OOXML-архива (%1 мс).").arg(m_maxDurationMs);
            if (m_codeOut) *m_codeOut = AiOoxmlErrorCode::TimeoutExceeded;
            return false;
        }
        if (m_remainingInFile <= 0) {
            if (m_errOut) *m_errOut = QStringLiteral("Повреждённый поток DEFLATE в OOXML-архиве (преждевременный конец данных).");
            if (m_codeOut) *m_codeOut = AiOoxmlErrorCode::CorruptArchive;
            return false;
        }
        const qint64 toRead = qMin<qint64>(65536, m_remainingInFile);
        m_chunk = m_file.read(toRead);
        m_chunkPos = 0;
        if (m_chunk.isEmpty()) {
            if (m_errOut) *m_errOut = QStringLiteral("Ошибка чтения сжатых данных из OOXML-архива.");
            if (m_codeOut) *m_codeOut = AiOoxmlErrorCode::CorruptArchive;
            return false;
        }
        m_remainingInFile -= m_chunk.size();
        m_bytesReadFromFile += m_chunk.size();
        return true;
    }

    bool refillChunk()
    {
        while (m_bitCount <= 56) {
            if (m_chunkPos >= m_chunk.size()) {
                if (m_bitCount > 0 && m_remainingInFile <= 0) {
                    // Caller may only need remaining buffered bits; fail only if still short
                    break;
                }
                if (!loadNextChunk()) return false;
            }
            const uchar b = static_cast<uchar>(m_chunk.at(m_chunkPos++));
            m_bitBuf |= (static_cast<quint64>(b) << m_bitCount);
            m_bitCount += 8;
        }
        return m_bitCount > 0;
    }

    QFile &m_file;
    qint64 m_remainingInFile = 0;
    const QElapsedTimer &m_elapsed;
    int m_maxDurationMs = 30000;
    QString *m_errOut = nullptr;
    AiOoxmlErrorCode *m_codeOut = nullptr;

    QByteArray m_chunk;
    qsizetype m_chunkPos = 0;
    qint64 m_bytesReadFromFile = 0;
    quint64 m_bitBuf = 0;
    int m_bitCount = 0;
};

struct HuffmanTree
{
    static constexpr int kMaxBits = 15;
    static constexpr int kMaxSyms = 288;

    std::array<int, kMaxBits + 1> count{};
    std::array<int, kMaxSyms> symbol{};
    int activeSymbols = 0;

    bool build(const int *lengths, int numSyms)
    {
        count.fill(0);
        symbol.fill(0);
        activeSymbols = 0;

        for (int s = 0; s < numSyms; ++s) {
            const int l = lengths[s];
            if (l < 0 || l > kMaxBits) return false;
            if (l > 0) {
                ++count[l];
                ++activeSymbols;
            }
        }

        if (activeSymbols == 0) {
            return true;
        }

        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        if (left > 0 && activeSymbols > 1) {
            return false;
        }

        std::array<int, kMaxBits + 1> offs{};
        for (int len = 1; len < kMaxBits; ++len) {
            offs[len + 1] = offs[len] + count[len];
        }
        for (int s = 0; s < numSyms; ++s) {
            if (lengths[s] != 0) {
                symbol[offs[lengths[s]]++] = s;
            }
        }
        return true;
    }

    int decode(ChunkedBitReader &br) const
    {
        if (activeSymbols == 0) return -1;
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            int bit = 0;
            if (!br.readBit(bit)) return -2;
            code |= bit;
            const int c = count[len];
            if (code - c < first) {
                return symbol[index + (code - first)];
            }
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return -1;
    }
};

const HuffmanTree &fixedLitLenTree()
{
    static const HuffmanTree tree = []() {
        HuffmanTree t;
        int lengths[288]{};
        int s = 0;
        for (; s < 144; ++s) lengths[s] = 8;
        for (; s < 256; ++s) lengths[s] = 9;
        for (; s < 280; ++s) lengths[s] = 7;
        for (; s < 288; ++s) lengths[s] = 8;
        t.build(lengths, 288);
        return t;
    }();
    return tree;
}

const HuffmanTree &fixedDistTree()
{
    static const HuffmanTree tree = []() {
        HuffmanTree t;
        int lengths[32]{};
        for (int s = 0; s < 32; ++s) lengths[s] = 5;
        t.build(lengths, 32);
        return t;
    }();
    return tree;
}

bool setError(QString *errOut, AiOoxmlErrorCode *codeOut, AiOoxmlErrorCode code, const QString &msg)
{
    if (errOut) *errOut = msg;
    if (codeOut) *codeOut = code;
    return false;
}

bool inflateDeflateStream(QFile &file,
                          qint64 compressedSize,
                          qint64 entryUncompressedSize,
                          qint64 cumulativeAlreadyRead,
                          const AiOoxmlLimits &limits,
                          const QElapsedTimer &elapsed,
                          QByteArray &outBytes,
                          QString *errOut,
                          AiOoxmlErrorCode *codeOut)
{
    outBytes.clear();
    if (entryUncompressedSize > 0 && entryUncompressedSize <= limits.maxEntryBytes) {
        outBytes.reserve(static_cast<qsizetype>(qMin<qint64>(entryUncompressedSize, 4LL * 1024 * 1024)));
    }

    ChunkedBitReader br(file, compressedSize, elapsed, limits.maxDurationMs, errOut, codeOut);

    static const std::array<int, 29> kLenBase = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13,
        15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
        67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const std::array<int, 29> kLenExtra = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
        1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
        4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const std::array<int, 30> kDistBase = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25,
        33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const std::array<int, 30> kDistExtra = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3,
        4, 4, 5, 5, 6, 6, 7, 7, 8, 8,
        9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static const std::array<int, 19> kCodeLenOrder = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    qint64 nextPeriodicCheckAt = 4096;

    auto checkLimitsOnGrowth = [&](qint64 addBytes) -> bool {
        const qint64 nextSize = static_cast<qint64>(outBytes.size()) + addBytes;
        if (nextSize > entryUncompressedSize) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                            QStringLiteral("Часть архива больше размера, записанного в каталоге (%1 байт): файл повреждён или подделан.")
                                .arg(entryUncompressedSize));
        }
        if (nextSize > limits.maxEntryBytes) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::SizeLimitExceeded,
                            QStringLiteral("Превышен лимит размера части OOXML (%1 > %2 байт).")
                                .arg(nextSize).arg(limits.maxEntryBytes));
        }
        if (cumulativeAlreadyRead + nextSize > limits.maxTotalBytes) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::SizeLimitExceeded,
                            QStringLiteral("Превышен суммарный лимит распакованного объёма OOXML (%1 > %2 байт).")
                                .arg(cumulativeAlreadyRead + nextSize).arg(limits.maxTotalBytes));
        }
        if (limits.maxCompressionRatio > 0 && nextSize >= limits.ratioCheckMinBytes) {
            const qint64 consumed = qMax<qint64>(1, br.bytesConsumed());
            if (nextSize / consumed > limits.maxCompressionRatio) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CompressionRatioExceeded,
                                QStringLiteral("Обнаружена подозрительная степень сжатия в OOXML-архиве (> %1:1).")
                                    .arg(limits.maxCompressionRatio));
            }
        }
        if (nextSize >= nextPeriodicCheckAt) {
            nextPeriodicCheckAt = nextSize + 4096;
            if (AiToolCancellation::isCancelled()) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::Cancelled,
                                QStringLiteral("Чтение документа остановлено пользователем."));
            }
            if (limits.maxDurationMs >= 0 && elapsed.elapsed() > limits.maxDurationMs) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::TimeoutExceeded,
                                QStringLiteral("Превышен лимит времени чтения OOXML-архива (%1 мс).").arg(limits.maxDurationMs));
            }
        }
        return true;
    };

    quint32 bfinal = 0;
    do {
        if (AiToolCancellation::isCancelled()) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::Cancelled,
                            QStringLiteral("Чтение документа остановлено пользователем."));
        }
        if (limits.maxDurationMs >= 0 && elapsed.elapsed() > limits.maxDurationMs) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::TimeoutExceeded,
                            QStringLiteral("Превышен лимит времени чтения OOXML-архива (%1 мс).").arg(limits.maxDurationMs));
        }

        quint32 btype = 0;
        if (!br.readBits(1, bfinal) || !br.readBits(2, btype)) {
            return false;
        }

        if (btype == 0) {
            // Uncompressed stored block
            br.alignToByte();
            QByteArray hdr;
            if (!br.readAlignedBytes(4, hdr)) return false;
            const quint16 len = readLe16(hdr.constData());
            const quint16 nlen = readLe16(hdr.constData() + 2);
            if ((len ^ 0xFFFFu) != nlen) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Повреждённый блок DEFLATE (несовпадение LEN/NLEN)."));
            }
            if (!checkLimitsOnGrowth(len)) return false;
            QByteArray rawBlock;
            if (!br.readAlignedBytes(len, rawBlock)) return false;
            outBytes.append(rawBlock);
            continue;
        }

        if (btype == 3) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                            QStringLiteral("Повреждённый блок DEFLATE (недопустимый тип BTYPE=3)."));
        }

        HuffmanTree dynLitLen;
        HuffmanTree dynDist;
        const HuffmanTree *litTree = nullptr;
        const HuffmanTree *distTree = nullptr;

        if (btype == 1) {
            litTree = &fixedLitLenTree();
            distTree = &fixedDistTree();
        } else {
            quint32 hlitRaw = 0, hdistRaw = 0, hclenRaw = 0;
            if (!br.readBits(5, hlitRaw) || !br.readBits(5, hdistRaw) || !br.readBits(4, hclenRaw)) {
                return false;
            }
            const int nlit = static_cast<int>(hlitRaw) + 257;
            const int ndist = static_cast<int>(hdistRaw) + 1;
            const int ncode = static_cast<int>(hclenRaw) + 4;
            if (nlit > 286 || ndist > 30) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Повреждённые таблицы Хаффмана в потоке DEFLATE."));
            }

            int clLengths[19]{};
            for (int i = 0; i < ncode; ++i) {
                quint32 v = 0;
                if (!br.readBits(3, v)) return false;
                clLengths[kCodeLenOrder[i]] = static_cast<int>(v);
            }

            HuffmanTree clTree;
            if (!clTree.build(clLengths, 19)) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Некорректное дерево длин кодов DEFLATE."));
            }

            int lengths[286 + 30]{};
            int idx = 0;
            while (idx < nlit + ndist) {
                const int sym = clTree.decode(br);
                if (sym == -2) return false;
                if (sym < 0) {
                    return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                    QStringLiteral("Ошибка декодирования таблицы кодов DEFLATE."));
                }
                if (sym < 16) {
                    lengths[idx++] = sym;
                } else {
                    int rep = 0;
                    int val = 0;
                    if (sym == 16) {
                        if (idx == 0) {
                            return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                            QStringLiteral("Недопустимый повтор кода DEFLATE в начале таблицы."));
                        }
                        val = lengths[idx - 1];
                        quint32 ex = 0;
                        if (!br.readBits(2, ex)) return false;
                        rep = 3 + static_cast<int>(ex);
                    } else if (sym == 17) {
                        quint32 ex = 0;
                        if (!br.readBits(3, ex)) return false;
                        rep = 3 + static_cast<int>(ex);
                    } else {
                        quint32 ex = 0;
                        if (!br.readBits(7, ex)) return false;
                        rep = 11 + static_cast<int>(ex);
                    }
                    if (idx + rep > nlit + ndist) {
                        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                        QStringLiteral("Выход повтора таблицы DEFLATE за границу."));
                    }
                    while (rep-- > 0) {
                        lengths[idx++] = val;
                    }
                }
            }

            if (lengths[256] == 0) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Отсутствует маркер конца блока DEFLATE (символ 256)."));
            }
            if (!dynLitLen.build(lengths, nlit) || !dynDist.build(lengths + nlit, ndist)) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Неполное или перегруженное дерево Хаффмана в DEFLATE."));
            }
            litTree = &dynLitLen;
            distTree = &dynDist;
        }

        // Decode compressed symbols for this block
        for (;;) {
            const int sym = litTree->decode(br);
            if (sym == -2) return false;
            if (sym < 0 || sym >= 286) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Недопустимый символ в сжатых данных DEFLATE."));
            }
            if (sym < 256) {
                if (!checkLimitsOnGrowth(1)) return false;
                outBytes.append(static_cast<char>(sym));
                continue;
            }
            if (sym == 256) {
                break; // end of block
            }

            const int lenIdx = sym - 257;
            quint32 extraL = 0;
            if (!br.readBits(kLenExtra[lenIdx], extraL)) return false;
            const int matchLen = kLenBase[lenIdx] + static_cast<int>(extraL);

            const int distSym = distTree->decode(br);
            if (distSym == -2) return false;
            if (distSym < 0 || distSym >= 30) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Недопустимый код смещения DEFLATE."));
            }
            quint32 extraD = 0;
            if (!br.readBits(kDistExtra[distSym], extraD)) return false;
            const qsizetype dist = kDistBase[distSym] + static_cast<qsizetype>(extraD);
            if (dist <= 0 || dist > outBytes.size()) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Смещение DEFLATE выходит за начало выходного потока."));
            }
            if (!checkLimitsOnGrowth(matchLen)) return false;
            const qsizetype basePos = outBytes.size() - dist;
            for (int k = 0; k < matchLen; ++k) {
                // Byte-by-byte append preserves RLE overlap semantics (dist < matchLen)
                outBytes.append(outBytes.at(basePos + k));
            }
        }
    } while (!bfinal);

    return true;
}

} // namespace

AiOoxmlScopedLimitsOverride::AiOoxmlScopedLimitsOverride(const AiOoxmlLimits &limits)
    : m_hadPrevious(g_hasScopedLimits)
    , m_previous(g_scopedLimits)
{
    g_hasScopedLimits = true;
    g_scopedLimits = limits;
}

AiOoxmlScopedLimitsOverride::~AiOoxmlScopedLimitsOverride()
{
    g_hasScopedLimits = m_hadPrevious;
    g_scopedLimits = m_previous;
}

AiOoxmlWorkDir::AiOoxmlWorkDir(const QString &prefix, const QString &baseDir)
    : m_dir([&]() {
        QString root = baseDir.trimmed();
        if (root.isEmpty()) {
            root = AiCadOfficeEngine::defaultTempDir();
        }
        QDir().mkpath(root);
        if (!root.endsWith(QLatin1Char('/')) && !root.endsWith(QLatin1Char('\\'))) {
            root += QLatin1Char('/');
        }
        const QString cleanPrefix = prefix.isEmpty() ? QStringLiteral("ooxml") : prefix;
        return root + cleanPrefix + QStringLiteral("_XXXXXX");
    }())
{
    m_dir.setAutoRemove(true);
}

bool AiOoxmlWorkDir::isValid() const
{
    return m_dir.isValid();
}

QString AiOoxmlWorkDir::path() const
{
    return m_dir.path();
}

QString AiOoxmlWorkDir::filePath(const QString &relativePath) const
{
    return m_dir.filePath(relativePath);
}

AiOoxmlArchive::~AiOoxmlArchive()
{
    close();
}

AiOoxmlLimits AiOoxmlArchive::effectiveDefaultLimits()
{
    if (g_hasScopedLimits) {
        return g_scopedLimits;
    }
    return AiOoxmlLimits{};
}

QString AiOoxmlArchive::normalizeEntryPath(const QString &rawPath, bool *isDirOut, QString *errOut)
{
    if (isDirOut) *isDirOut = false;

    for (const QChar ch : rawPath) {
        const ushort code = ch.unicode();
        if (code == 0 || code < 0x20) {
            if (errOut) *errOut = QStringLiteral("Имя записи в архиве содержит управляющий символ.");
            return {};
        }
    }

    QString norm = rawPath;
    norm.replace(QLatin1Char('\\'), QLatin1Char('/'));

    if (norm.startsWith(QLatin1Char('/'))) {
        if (errOut) *errOut = QStringLiteral("Недопустимый абсолютный путь внутри архива: %1").arg(rawPath);
        return {};
    }
    if (norm.size() >= 2 && norm.at(1) == QLatin1Char(':') && norm.at(0).isLetter()) {
        if (errOut) *errOut = QStringLiteral("Недопустимый путь с буквой диска внутри архива: %1").arg(rawPath);
        return {};
    }

    const bool trailingSlash = norm.endsWith(QLatin1Char('/'));
    const QStringList rawSegs = norm.split(QLatin1Char('/'), Qt::KeepEmptyParts);
    QStringList cleanSegs;
    for (int i = 0; i < rawSegs.size(); ++i) {
        const QString &seg = rawSegs.at(i);
        if (seg.isEmpty()) {
            if (trailingSlash && i == rawSegs.size() - 1) {
                continue;
            }
            if (errOut) *errOut = QStringLiteral("Недопустимый путь с пустым сегментом внутри архива: %1").arg(rawPath);
            return {};
        }
        if (seg == QLatin1String(".") || seg == QLatin1String("..")) {
            if (errOut) *errOut = QStringLiteral("Обнаружен выход за пределы контейнера (path traversal): %1").arg(rawPath);
            return {};
        }
        cleanSegs.append(seg);
    }

    if (cleanSegs.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Пустое имя записи внутри архива.");
        return {};
    }

    if (isDirOut) *isDirOut = trailingSlash;
    return cleanSegs.join(QLatin1Char('/'));
}

QString AiOoxmlArchive::resolveRelativePartPath(const QString &baseDirPart, const QString &relTarget, QString *errOut)
{
    QString tgt = relTarget.trimmed();
    tgt.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (tgt.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Пустая ссылка на часть OOXML.");
        return {};
    }
    if (tgt.contains(QStringLiteral("://")) ||
        tgt.startsWith(QStringLiteral("//")) ||
        (tgt.size() >= 2 && tgt.at(1) == QLatin1Char(':') && tgt.at(0).isLetter())) {
        if (errOut) *errOut = QStringLiteral("Внешняя или абсолютная ссылка внутри OOXML отклонена: %1").arg(relTarget);
        return {};
    }

    QString combined;
    if (tgt.startsWith(QLatin1Char('/'))) {
        combined = tgt.mid(1);
    } else {
        QString base = baseDirPart;
        base.replace(QLatin1Char('\\'), QLatin1Char('/'));
        while (base.startsWith(QLatin1Char('/'))) base.remove(0, 1);
        while (base.endsWith(QLatin1Char('/'))) base.chop(1);
        combined = base.isEmpty() ? tgt : (base + QLatin1Char('/') + tgt);
    }

    QStringList stack;
    const QStringList segs = combined.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &seg : segs) {
        if (seg == QLatin1String(".")) continue;
        if (seg == QLatin1String("..")) {
            if (stack.isEmpty()) {
                if (errOut) *errOut = QStringLiteral("Ссылка выходит за корень OOXML-пакета: %1").arg(relTarget);
                return {};
            }
            stack.removeLast();
            continue;
        }
        stack.append(seg);
    }
    if (stack.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Ссылка не указывает на часть OOXML: %1").arg(relTarget);
        return {};
    }
    return stack.join(QLatin1Char('/'));
}

QString AiOoxmlArchive::describeNonZipFormat(const QByteArray &magic)
{
    static const unsigned char kOleMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    QString kind = QStringLiteral("не ZIP/OOXML");
    if (magic.size() >= 8 && std::memcmp(magic.constData(), kOleMagic, 8) == 0) {
        kind = QStringLiteral("старый бинарный формат Office 97–2003 (OLE2 .doc/.xls)");
    } else if (magic.trimmed().startsWith("{\\rtf")) {
        kind = QStringLiteral("RTF-документ");
    } else if (magic.startsWith("%PDF-")) {
        kind = QStringLiteral("PDF-документ");
    }
    return kind;
}

void AiOoxmlArchive::close()
{
    m_open = false;
    m_zipPath.clear();
    m_fileSize = 0;
    m_cumulativeBytesRead = 0;
    m_entries.clear();
    m_partIndexByLowerName.clear();
}

bool AiOoxmlArchive::checkCancellationOrTimeout(QString *errOut, AiOoxmlErrorCode *codeOut) const
{
    if (AiToolCancellation::isCancelled()) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::Cancelled,
                        QStringLiteral("Чтение документа остановлено пользователем."));
    }
    if (m_limits.maxDurationMs >= 0 && m_elapsed.elapsed() > m_limits.maxDurationMs) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::TimeoutExceeded,
                        QStringLiteral("Превышен лимит времени чтения OOXML-архива (%1 мс).").arg(m_limits.maxDurationMs));
    }
    return true;
}

bool AiOoxmlArchive::open(const QString &zipPath,
                          const AiOoxmlLimits &limits,
                          QString *errOut,
                          AiOoxmlErrorCode *codeOut)
{
    close();
    m_limits = limits;
    m_elapsed.restart();

    if (AiToolCancellation::isCancelled()) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::Cancelled,
                        QStringLiteral("Чтение документа остановлено пользователем."));
    }

    const QFileInfo fi(zipPath);
    if (!fi.exists() || !fi.isFile() || fi.size() < 22) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::FileMissingOrEmpty,
                        QStringLiteral("Файл архива отсутствует или пуст (%1 байт).").arg(fi.exists() ? fi.size() : 0));
    }
    if (fi.size() > limits.maxArchiveFileBytes) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::SizeLimitExceeded,
                        QStringLiteral("Размер OOXML-файла превышает допустимый предел (%1 > %2 байт).")
                            .arg(fi.size()).arg(limits.maxArchiveFileBytes));
    }

    QFile file(zipPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("Не удалось открыть архив «%1»: %2.").arg(fi.fileName(), file.errorString()));
    }
    m_fileSize = file.size();

    const QByteArray magic = file.read(8);
    if (!magic.startsWith("PK\x03\x04") && !magic.startsWith("PK\x05\x06")) {
        const QString kind = describeNonZipFormat(magic);
        return setError(errOut, codeOut, AiOoxmlErrorCode::NotZipArchive,
                        QStringLiteral("Файл «%1» не является современным архивом OOXML (.docx/.xlsx) — обнаружен формат: %2. "
                                       "Если файл повреждён, не пытайтесь повторно открывать/конвертировать его другими Excel/Word-инструментами — сразу сообщите пользователю.")
                            .arg(fi.fileName(), kind));
    }

    // Search backwards for End of Central Directory (EOCD) signature 0x06054B50
    const qint64 tailSize = qMin<qint64>(m_fileSize, 65557);
    if (!file.seek(m_fileSize - tailSize)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("Не удалось прочитать каталог OOXML-архива."));
    }
    const QByteArray tail = file.read(tailSize);
    if (tail.size() < 22) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Файл архива обрезан (слишком короткий для заголовка ZIP)."));
    }

    qint64 eocdPosInTail = -1;
    for (qint64 pos = tail.size() - 22; pos >= 0; --pos) {
        if (static_cast<uchar>(tail.at(pos)) == 0x50 &&
            static_cast<uchar>(tail.at(pos + 1)) == 0x4B &&
            static_cast<uchar>(tail.at(pos + 2)) == 0x05 &&
            static_cast<uchar>(tail.at(pos + 3)) == 0x06) {
            const quint16 commentLen = readLe16(tail.constData() + pos + 20);
            if (pos + 22 + commentLen == tail.size()) {
                eocdPosInTail = pos;
                break;
            }
        }
    }
    if (eocdPosInTail < 0) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Повреждённый OOXML-архив: не найден каталог End of Central Directory."));
    }

    const qint64 eocdAbsOffset = (m_fileSize - tailSize) + eocdPosInTail;
    const char *eocdPtr = tail.constData() + eocdPosInTail;
    const quint16 diskNo = readLe16(eocdPtr + 4);
    const quint16 cdDiskNo = readLe16(eocdPtr + 6);
    const quint16 diskEntries16 = readLe16(eocdPtr + 8);
    const quint16 totalEntries16 = readLe16(eocdPtr + 10);
    quint64 cdSize = readLe32(eocdPtr + 12);
    quint64 cdOffset = readLe32(eocdPtr + 16);
    quint64 declaredEntries = totalEntries16;

    if (diskNo != 0 || cdDiskNo != 0 || diskEntries16 != totalEntries16) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Многотомные или несогласованные ZIP-архивы не поддерживаются для OOXML."));
    }

    // Handle ZIP64 EOCD if present
    if ((totalEntries16 == 0xFFFFu || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu) && eocdAbsOffset >= 20) {
        if (!file.seek(eocdAbsOffset - 20)) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                            QStringLiteral("Не удалось прочитать заголовок ZIP64."));
        }
        const QByteArray loc = file.read(20);
        if (loc.size() == 20 && readLe32(loc.constData()) == 0x07064B50u) {
            const quint64 zip64EocdOffset = readLe64(loc.constData() + 8);
            if (zip64EocdOffset + 56 > static_cast<quint64>(eocdAbsOffset) || !file.seek(static_cast<qint64>(zip64EocdOffset))) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Повреждённый заголовок ZIP64 EOCD."));
            }
            const QByteArray z64 = file.read(56);
            if (z64.size() != 56 || readLe32(z64.constData()) != 0x06064B50u) {
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Некорректная сигнатура ZIP64 EOCD."));
            }
            declaredEntries = readLe64(z64.constData() + 32);
            cdSize = readLe64(z64.constData() + 40);
            cdOffset = readLe64(z64.constData() + 48);
        }
    }

    if (declaredEntries > static_cast<quint64>(limits.maxParts)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::PartCountLimitExceeded,
                        QStringLiteral("Превышен лимит числа частей OOXML-контейнера (%1 > %2).")
                            .arg(declaredEntries).arg(limits.maxParts));
    }

    if (cdOffset > static_cast<quint64>(eocdAbsOffset) ||
        cdSize > static_cast<quint64>(eocdAbsOffset) - cdOffset ||
        cdSize > static_cast<quint64>(limits.maxArchiveFileBytes)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Некорректные смещения центрального каталога OOXML-архива."));
    }

    if (!file.seek(static_cast<qint64>(cdOffset))) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("Не удалось перейти к центральному каталогу OOXML-архива."));
    }
    const QByteArray cdBytes = file.read(static_cast<qint64>(cdSize));
    if (cdBytes.size() != static_cast<qsizetype>(cdSize)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Не удалось полностью прочитать центральный каталог OOXML-архива."));
    }

    qsizetype cursor = 0;
    quint64 parsedCount = 0;
    m_entries.reserve(static_cast<qsizetype>(qMin<quint64>(declaredEntries, 1024)));

    while (cursor < cdBytes.size()) {
        if ((parsedCount & 127u) == 0 && !checkCancellationOrTimeout(errOut, codeOut)) {
            close();
            return false;
        }
        if (cursor + 46 > cdBytes.size()) {
            close();
            return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                            QStringLiteral("Повреждённая запись центрального каталога OOXML-архива."));
        }
        const char *rec = cdBytes.constData() + cursor;
        if (readLe32(rec) != 0x02014B50u) {
            close();
            return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                            QStringLiteral("Неверная сигнатура записи в центральном каталоге OOXML-архива."));
        }

        ++parsedCount;
        if (parsedCount > static_cast<quint64>(limits.maxParts)) {
            close();
            return setError(errOut, codeOut, AiOoxmlErrorCode::PartCountLimitExceeded,
                            QStringLiteral("Превышен лимит числа частей OOXML-контейнера (> %1).")
                                .arg(limits.maxParts));
        }

        const quint16 versionMadeBy = readLe16(rec + 4);
        const quint16 gpbf = readLe16(rec + 8);
        const quint16 method = readLe16(rec + 10);
        const quint32 crc = readLe32(rec + 16);
        quint64 compSize = readLe32(rec + 20);
        quint64 uncompSize = readLe32(rec + 24);
        const quint16 nameLen = readLe16(rec + 28);
        const quint16 extraLen = readLe16(rec + 30);
        const quint16 commentLen = readLe16(rec + 32);
        const quint32 externalAttr = readLe32(rec + 38);
        quint64 localOffset = readLe32(rec + 42);

        const qsizetype recTotalLen = 46 + nameLen + extraLen + commentLen;
        if (cursor + recTotalLen > cdBytes.size()) {
            close();
            return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                            QStringLiteral("Запись центрального каталога выходит за пределы архива."));
        }

        // Parse ZIP64 extra field if needed
        if (compSize == 0xFFFFFFFFu || uncompSize == 0xFFFFFFFFu || localOffset == 0xFFFFFFFFu) {
            const char *extra = rec + 46 + nameLen;
            qsizetype ep = 0;
            while (ep + 4 <= extraLen) {
                const quint16 hdrId = readLe16(extra + ep);
                const quint16 fldSize = readLe16(extra + ep + 2);
                ep += 4;
                if (ep + fldSize > extraLen) break;
                if (hdrId == 0x0001u) {
                    qsizetype fp = 0;
                    if (uncompSize == 0xFFFFFFFFu && fp + 8 <= fldSize) {
                        uncompSize = readLe64(extra + ep + fp);
                        fp += 8;
                    }
                    if (compSize == 0xFFFFFFFFu && fp + 8 <= fldSize) {
                        compSize = readLe64(extra + ep + fp);
                        fp += 8;
                    }
                    if (localOffset == 0xFFFFFFFFu && fp + 8 <= fldSize) {
                        localOffset = readLe64(extra + ep + fp);
                    }
                    break;
                }
                ep += fldSize;
            }
        }

        // Reject POSIX symbolic links inside archive
        const quint8 hostOs = static_cast<quint8>((versionMadeBy >> 8) & 0xFFu);
        const quint32 posixMode = (externalAttr >> 16) & 0xFFFFu;
        if (hostOs == 3 && (posixMode & 0xF000u) == 0xA000u) {
            close();
            return setError(errOut, codeOut, AiOoxmlErrorCode::SymlinkEntry,
                            QStringLiteral("Архив содержит символическую ссылку, чтение запрещено."));
        }

        const QByteArray rawNameBytes(rec + 46, nameLen);
        const QString rawName = decodeZipEntryName(rawNameBytes, gpbf);
        bool isDir = false;
        QString normErr;
        const QString cleanName = normalizeEntryPath(rawName, &isDir, &normErr);
        if (cleanName.isEmpty()) {
            close();
            return setError(errOut, codeOut, AiOoxmlErrorCode::PathTraversal, normErr);
        }

        if (!isDir) {
            const QString lowerKey = cleanName.toLower();
            if (m_partIndexByLowerName.contains(lowerKey)) {
                close();
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Архив содержит дублирующуюся часть OOXML: %1.").arg(cleanName));
            }
            m_partIndexByLowerName.insert(lowerKey, m_entries.size());
        }

        AiOoxmlEntryInfo info;
        info.name = cleanName;
        info.compressionMethod = method;
        info.generalPurposeFlags = gpbf;
        info.crc32 = crc;
        info.compressedSize = compSize;
        info.uncompressedSize = uncompSize;
        info.localHeaderOffset = localOffset;
        info.isDirectory = isDir;
        m_entries.append(info);

        cursor += recTotalLen;
    }

    if (parsedCount != declaredEntries) {
        close();
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Несоответствие числа записей в заголовке ZIP (%1 vs %2).")
                            .arg(parsedCount).arg(declaredEntries));
    }

    m_zipPath = zipPath;
    m_open = true;
    return true;
}

QStringList AiOoxmlArchive::partNames() const
{
    QStringList names;
    names.reserve(m_entries.size());
    for (const AiOoxmlEntryInfo &e : m_entries) {
        if (!e.isDirectory) {
            names.append(e.name);
        }
    }
    return names;
}

bool AiOoxmlArchive::hasPart(const QString &partName) const
{
    const QString norm = normalizeEntryPath(partName);
    if (norm.isEmpty()) return false;
    return m_partIndexByLowerName.contains(norm.toLower());
}

QStringList AiOoxmlArchive::matchingParts(const QString &prefix, const QString &suffix) const
{
    QStringList out;
    const QString pLow = prefix.toLower();
    const QString sLow = suffix.toLower();
    for (const AiOoxmlEntryInfo &e : m_entries) {
        if (e.isDirectory) continue;
        const QString nLow = e.name.toLower();
        if (!pLow.isEmpty() && !nLow.startsWith(pLow)) continue;
        if (!sLow.isEmpty() && !nLow.endsWith(sLow)) continue;
        out.append(e.name);
    }
    return out;
}

bool AiOoxmlArchive::readPart(const QString &partName,
                              QByteArray &outBytes,
                              QString *errOut,
                              AiOoxmlErrorCode *codeOut)
{
    outBytes.clear();
    if (!m_open) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("OOXML-архив не открыт."));
    }
    if (!checkCancellationOrTimeout(errOut, codeOut)) {
        return false;
    }

    const QString norm = normalizeEntryPath(partName, nullptr, errOut);
    if (norm.isEmpty()) {
        if (codeOut) *codeOut = AiOoxmlErrorCode::PathTraversal;
        return false;
    }
    const int idx = m_partIndexByLowerName.value(norm.toLower(), -1);
    if (idx < 0 || idx >= m_entries.size()) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::FileMissingOrEmpty,
                        QStringLiteral("Часть «%1» отсутствует в OOXML-архиве.").arg(norm));
    }
    return readEntryData(m_entries.at(idx), outBytes, errOut, codeOut);
}

bool AiOoxmlArchive::readEntryData(const AiOoxmlEntryInfo &entry,
                                   QByteArray &outBytes,
                                   QString *errOut,
                                   AiOoxmlErrorCode *codeOut)
{
    outBytes.clear();
    if (!checkCancellationOrTimeout(errOut, codeOut)) {
        return false;
    }
    if (entry.generalPurposeFlags & 0x0001u) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::EncryptedEntry,
                        QStringLiteral("Часть «%1» зашифрована паролем и не может быть прочитана.").arg(entry.name));
    }
    if (entry.compressionMethod != 0 && entry.compressionMethod != 8) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::UnsupportedCompression,
                        QStringLiteral("Часть «%1» использует неподдерживаемый метод сжатия ZIP (%2).")
                            .arg(entry.name).arg(entry.compressionMethod));
    }
    if (entry.uncompressedSize > static_cast<quint64>(m_limits.maxEntryBytes)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::SizeLimitExceeded,
                        QStringLiteral("Размер части «%1» (%2 байт) превышает лимит (%3 байт).")
                            .arg(entry.name).arg(entry.uncompressedSize).arg(m_limits.maxEntryBytes));
    }
    if (m_cumulativeBytesRead + static_cast<qint64>(entry.uncompressedSize) > m_limits.maxTotalBytes) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::SizeLimitExceeded,
                        QStringLiteral("Суммарный размер распакованных частей превышает лимит (%1 байт).")
                            .arg(m_limits.maxTotalBytes));
    }

    if (entry.localHeaderOffset + 30 > static_cast<quint64>(m_fileSize)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Некорректное смещение локального заголовка для части «%1».").arg(entry.name));
    }

    QFile file(m_zipPath);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(static_cast<qint64>(entry.localHeaderOffset))) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("Не удалось прочитать заголовок части «%1».").arg(entry.name));
    }
    const QByteArray lfh = file.read(30);
    if (lfh.size() != 30 || readLe32(lfh.constData()) != 0x04034B50u) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Повреждённый локальный заголовок для части «%1».").arg(entry.name));
    }
    const quint16 lfhNameLen = readLe16(lfh.constData() + 26);
    const quint16 lfhExtraLen = readLe16(lfh.constData() + 28);
    const quint64 dataOffset = entry.localHeaderOffset + 30 + lfhNameLen + lfhExtraLen;
    if (dataOffset > static_cast<quint64>(m_fileSize) ||
        entry.compressedSize > static_cast<quint64>(m_fileSize) - dataOffset) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Сжатые данные части «%1» выходят за пределы файла.").arg(entry.name));
    }
    if (!file.seek(static_cast<qint64>(dataOffset))) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("Ошибка позиционирования на данные части «%1».").arg(entry.name));
    }

    if (entry.compressionMethod == 0) {
        if (entry.compressedSize != entry.uncompressedSize) {
            return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                            QStringLiteral("Несогласованный размер STORE-записи «%1».").arg(entry.name));
        }
        outBytes.reserve(static_cast<qsizetype>(entry.uncompressedSize));
        qint64 remaining = static_cast<qint64>(entry.compressedSize);
        while (remaining > 0) {
            if (!checkCancellationOrTimeout(errOut, codeOut)) {
                outBytes.clear();
                return false;
            }
            const qint64 want = qMin<qint64>(65536, remaining);
            const QByteArray chunk = file.read(want);
            if (chunk.size() != want) {
                outBytes.clear();
                return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                                QStringLiteral("Обрезаны данные части «%1».").arg(entry.name));
            }
            outBytes.append(chunk);
            remaining -= want;
        }
    } else {
        if (!inflateDeflateStream(file,
                                  static_cast<qint64>(entry.compressedSize),
                                  static_cast<qint64>(entry.uncompressedSize),
                                  m_cumulativeBytesRead,
                                  m_limits,
                                  m_elapsed,
                                  outBytes,
                                  errOut,
                                  codeOut)) {
            outBytes.clear();
            return false;
        }
    }

    if (static_cast<quint64>(outBytes.size()) != entry.uncompressedSize) {
        outBytes.clear();
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Фактический размер части «%1» (%2) не совпадает с каталогом (%3).")
                            .arg(entry.name).arg(outBytes.size()).arg(entry.uncompressedSize));
    }

    const quint32 actualCrc = updateCrc32(0u, outBytes.constData(), outBytes.size());
    if (actualCrc != entry.crc32) {
        outBytes.clear();
        return setError(errOut, codeOut, AiOoxmlErrorCode::CorruptArchive,
                        QStringLiteral("Ошибка контрольной суммы CRC-32 в части «%1».").arg(entry.name));
    }

    m_cumulativeBytesRead += outBytes.size();
    return true;
}

bool AiOoxmlArchive::extractAllToDir(const QString &destDir,
                                     QString *errOut,
                                     AiOoxmlErrorCode *codeOut)
{
    if (!m_open) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("OOXML-архив не открыт."));
    }
    if (!QDir().mkpath(destDir)) {
        return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                        QStringLiteral("Не удалось создать каталог распаковки «%1».").arg(destDir));
    }

    const QString canonicalDest = QDir::cleanPath(QFileInfo(destDir).canonicalFilePath());
    QStringList createdFiles;

    auto rollbackCreated = [&]() {
        for (const QString &f : createdFiles) {
            QFile::remove(f);
        }
    };

    for (const AiOoxmlEntryInfo &entry : m_entries) {
        if (!checkCancellationOrTimeout(errOut, codeOut)) {
            rollbackCreated();
            return false;
        }
        if (entry.isDirectory) {
            QDir(destDir).mkpath(entry.name);
            continue;
        }

        const QString targetPath = QDir::cleanPath(destDir + QLatin1Char('/') + entry.name);
        // Defensive containment verification against canonical destination
        const QString relCheck = QDir(canonicalDest).relativeFilePath(targetPath);
        if (!canonicalDest.isEmpty() &&
            (relCheck.startsWith(QStringLiteral("../")) || relCheck == QLatin1String("..") || QDir::isAbsolutePath(relCheck))) {
            rollbackCreated();
            return setError(errOut, codeOut, AiOoxmlErrorCode::PathTraversal,
                            QStringLiteral("Выход целевого пути за каталог распаковки: %1").arg(entry.name));
        }

        QByteArray data;
        if (!readEntryData(entry, data, errOut, codeOut)) {
            rollbackCreated();
            return false;
        }

        const QFileInfo tfi(targetPath);
        if (!QDir().mkpath(tfi.absolutePath())) {
            rollbackCreated();
            return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                            QStringLiteral("Не удалось создать подкаталог для «%1».").arg(entry.name));
        }

        QFile outFile(targetPath);
        if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            rollbackCreated();
            return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                            QStringLiteral("Не удалось записать файл «%1»: %2.").arg(entry.name, outFile.errorString()));
        }
        const qint64 written = outFile.write(data);
        outFile.close();
        if (written != data.size()) {
            QFile::remove(targetPath);
            rollbackCreated();
            return setError(errOut, codeOut, AiOoxmlErrorCode::IoError,
                            QStringLiteral("Ошибка записи файла «%1» на диск.").arg(entry.name));
        }
        createdFiles.append(targetPath);
    }

    return true;
}

bool AiOoxmlArchive::extractZipToDir(const QString &zipPath,
                                     const QString &destDir,
                                     QString *errOut,
                                     const AiOoxmlLimits &limits,
                                     AiOoxmlErrorCode *codeOut)
{
    AiOoxmlArchive archive;
    if (!archive.open(zipPath, limits, errOut, codeOut)) {
        return false;
    }
    return archive.extractAllToDir(destDir, errOut, codeOut);
}
