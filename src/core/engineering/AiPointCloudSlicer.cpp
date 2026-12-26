#include "AiPointCloudSlicer.h"

#include "AiFileBoundaryPolicy.h"
#include "AiToolCancellation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace {

template <typename T>
T readLe(const char *p)
{
    T val{};
    std::memcpy(&val, p, sizeof(T));
    return val;
}

std::uint8_t normalizeLasColorChannel(std::uint16_t v)
{
    return (v > 255u) ? static_cast<std::uint8_t>(v >> 8) : static_cast<std::uint8_t>(v);
}

struct VoxelKey
{
    std::int32_t vx = 0;
    std::int32_t vy = 0;
    std::int32_t vz = 0;

    bool operator==(const VoxelKey &o) const noexcept
    {
        return vx == o.vx && vy == o.vy && vz == o.vz;
    }
};

struct VoxelKeyHash
{
    std::size_t operator()(const VoxelKey &k) const noexcept
    {
        std::uint64_t h = static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.vx)) * 73856093ULL;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.vy)) * 19349663ULL;
        h ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.vz)) * 83492791ULL;
        return static_cast<std::size_t>(h ^ (h >> 33));
    }
};

struct VoxelAccum
{
    double sumX = 0.0;
    double sumY = 0.0;
    double sumZ = 0.0;
    std::uint32_t sumR = 0;
    std::uint32_t sumG = 0;
    std::uint32_t sumB = 0;
    std::uint32_t count = 0;
    std::uint8_t classification = 0;
    bool hasRgb = false;
};

class StreamingPointIngestor
{
public:
    explicit StreamingPointIngestor(const AiPointCloudLoadOptions &opts)
        : mOpts(opts)
        , mUseVoxel(opts.voxelSizeM > 1e-6)
        , mInvVoxel(mUseVoxel ? (1.0 / opts.voxelSizeM) : 0.0)
    {
    }

    void presetOriginShift(double sx, double sy, double sz)
    {
        mShiftLocked = true;
        mShiftX = sx;
        mShiftY = sy;
        mShiftZ = sz;
    }

    bool addPoint(double worldX,
                  double worldY,
                  double worldZ,
                  std::uint8_t classification,
                  bool hasRgb,
                  std::uint8_t r,
                  std::uint8_t g,
                  std::uint8_t b)
    {
        if (!std::isfinite(worldX) || !std::isfinite(worldY) || !std::isfinite(worldZ)) {
            return true;
        }
        const double mx = worldX * mOpts.coordScaleToMeters;
        const double my = worldY * mOpts.coordScaleToMeters;
        const double mz = worldZ * mOpts.coordScaleToMeters;

        if (!mShiftLocked) {
            mShiftLocked = true;
            if (mOpts.autoOriginShift && std::hypot(mx, my) >= mOpts.originShiftThresholdM) {
                mShiftX = std::floor(mx);
                mShiftY = std::floor(my);
                mShiftZ = 0.0;
            }
        }

        const double lx = mx - mShiftX;
        const double ly = my - mShiftY;
        const double lz = mz - mShiftZ;
        ++mRawCount;
        if (hasRgb) mAnyRgb = true;
        if (classification != 0) mAnyClass = true;

        if (mUseVoxel) {
            const double gx = std::floor(lx * mInvVoxel);
            const double gy = std::floor(ly * mInvVoxel);
            const double gz = std::floor(lz * mInvVoxel);
            if (std::fabs(gx) > 2e9 || std::fabs(gy) > 2e9 || std::fabs(gz) > 2e9) {
                return true; // Skip absurd extreme outlier far outside int32 voxel range
            }
            const VoxelKey key{
                static_cast<std::int32_t>(gx),
                static_cast<std::int32_t>(gy),
                static_cast<std::int32_t>(gz)
            };
            auto it = mVoxels.find(key);
            if (it == mVoxels.end()) {
                if (static_cast<int>(mVoxels.size()) >= mOpts.maxRetainedPoints) {
                    mTruncated = true;
                    return false;
                }
                VoxelAccum acc;
                acc.sumX = lx;
                acc.sumY = ly;
                acc.sumZ = lz;
                acc.count = 1;
                acc.classification = classification;
                acc.hasRgb = hasRgb;
                if (hasRgb) { acc.sumR = r; acc.sumG = g; acc.sumB = b; }
                mVoxels.emplace(key, acc);
            } else {
                VoxelAccum &acc = it->second;
                acc.sumX += lx;
                acc.sumY += ly;
                acc.sumZ += lz;
                ++acc.count;
                if (hasRgb) {
                    acc.hasRgb = true;
                    acc.sumR += r;
                    acc.sumG += g;
                    acc.sumB += b;
                }
                if (classification != 0 && acc.classification == 0) {
                    acc.classification = classification;
                }
            }
        } else {
            if (static_cast<int>(mDirectPoints.size()) >= mOpts.maxRetainedPoints) {
                mTruncated = true;
                return false;
            }
            AiPointCloudPoint pt;
            pt.x = lx;
            pt.y = ly;
            pt.z = lz;
            pt.classification = classification;
            pt.hasRgb = hasRgb;
            pt.r = r;
            pt.g = g;
            pt.b = b;
            mDirectPoints.push_back(pt);
        }

        if (mRawCount >= mOpts.maxRawPoints) {
            mTruncated = true;
            return false;
        }
        return true;
    }

    void finalize(AiPointCloudData &out)
    {
        out.rawPointCount = mRawCount;
        out.originShiftX = mShiftX;
        out.originShiftY = mShiftY;
        out.originShiftZ = mShiftZ;
        out.hasRgb = mAnyRgb;
        out.hasClassification = mAnyClass;

        if (mUseVoxel) {
            out.points.clear();
            out.points.reserve(mVoxels.size());
            for (const auto &kv : mVoxels) {
                const VoxelAccum &acc = kv.second;
                const double inv = 1.0 / static_cast<double>(acc.count);
                AiPointCloudPoint pt;
                pt.x = acc.sumX * inv;
                pt.y = acc.sumY * inv;
                pt.z = acc.sumZ * inv;
                pt.classification = acc.classification;
                pt.hasRgb = acc.hasRgb;
                if (acc.hasRgb) {
                    pt.r = static_cast<std::uint8_t>(qBound<std::uint32_t>(0u, acc.sumR / acc.count, 255u));
                    pt.g = static_cast<std::uint8_t>(qBound<std::uint32_t>(0u, acc.sumG / acc.count, 255u));
                    pt.b = static_cast<std::uint8_t>(qBound<std::uint32_t>(0u, acc.sumB / acc.count, 255u));
                }
                out.points.push_back(pt);
            }
        } else {
            out.points = std::move(mDirectPoints);
        }
        out.voxelPointCount = static_cast<int>(out.points.size());
        if (mTruncated) {
            out.limitations.append(QStringLiteral("Достигнут лимит потокового чтения (%1 сырых точек / %2 вокселей): облако усечено.")
                                       .arg(mRawCount).arg(out.voxelPointCount));
        }
    }

private:
    const AiPointCloudLoadOptions &mOpts;
    bool mUseVoxel = true;
    double mInvVoxel = 50.0;
    bool mShiftLocked = false;
    double mShiftX = 0.0;
    double mShiftY = 0.0;
    double mShiftZ = 0.0;
    std::uint64_t mRawCount = 0;
    bool mAnyRgb = false;
    bool mAnyClass = false;
    bool mTruncated = false;
    std::unordered_map<VoxelKey, VoxelAccum, VoxelKeyHash> mVoxels;
    std::vector<AiPointCloudPoint> mDirectPoints;
};

bool parseLasFile(QFile &file,
                  const AiPointCloudLoadOptions &opts,
                  StreamingPointIngestor &ingestor,
                  AiPointCloudData &out)
{
    const qint64 fileSize = file.size();
    if (fileSize < 227) {
        out.error = QStringLiteral("LAS-файл повреждён или усечён: размер меньше минимального заголовка 227 байт.");
        return false;
    }

    QByteArray hdr = file.read(375);
    if (hdr.size() < 227) {
        out.error = QStringLiteral("Не удалось прочитать заголовок LAS-файла.");
        return false;
    }
    const char *h = hdr.constData();
    if (std::memcmp(h, "LASF", 4) != 0) {
        out.error = QStringLiteral("Некорректная сигнатура LAS-файла (ожидается 'LASF').");
        return false;
    }

    const std::uint8_t verMajor = static_cast<std::uint8_t>(h[24]);
    const std::uint8_t verMinor = static_cast<std::uint8_t>(h[25]);
    if (verMajor != 1 || verMinor < 2 || verMinor > 4) {
        out.error = QStringLiteral("Неподдерживаемая версия LAS %1.%2 (поддерживаются ASPRS LAS 1.2–1.4).")
                        .arg(verMajor).arg(verMinor);
        return false;
    }
    out.lasVersionMajor = verMajor;
    out.lasVersionMinor = verMinor;

    const std::uint16_t headerSize = readLe<std::uint16_t>(h + 94);
    const std::uint32_t offsetToPoints = readLe<std::uint32_t>(h + 96);
    const std::uint8_t rawPdrf = static_cast<std::uint8_t>(h[104]);
    if ((rawPdrf & 0xC0u) != 0u) {
        out.error = QStringLiteral("Файл сжат в формате LAZ (биты сжатия PDRF установлены): распакуйте в несжатый LAS.");
        return false;
    }
    const int pdrf = static_cast<int>(rawPdrf & 0x3Fu);
    const std::uint16_t recordLen = readLe<std::uint16_t>(h + 105);
    const std::uint32_t legacyCount = readLe<std::uint32_t>(h + 107);

    std::uint64_t pointCount = legacyCount;
    if (verMinor >= 4) {
        if (headerSize < 375 || hdr.size() < 375) {
            out.error = QStringLiteral("Заголовок LAS 1.4 повреждён или усечён (требуется >= 375 байт).");
            return false;
        }
        const std::uint64_t extCount = readLe<std::uint64_t>(h + 247);
        if (extCount > 0) pointCount = extCount;
    }

    int minRecLen = 0;
    int classOffset = 15;
    bool maskClass5Bit = true;
    int rgbOffset = -1;
    switch (pdrf) {
    case 0: minRecLen = 20; classOffset = 15; maskClass5Bit = true;  rgbOffset = -1; break;
    case 1: minRecLen = 28; classOffset = 15; maskClass5Bit = true;  rgbOffset = -1; break;
    case 2: minRecLen = 26; classOffset = 15; maskClass5Bit = true;  rgbOffset = 20; break;
    case 3: minRecLen = 34; classOffset = 15; maskClass5Bit = true;  rgbOffset = 28; break;
    case 6: minRecLen = 30; classOffset = 16; maskClass5Bit = false; rgbOffset = -1; break;
    case 7: minRecLen = 36; classOffset = 16; maskClass5Bit = false; rgbOffset = 30; break;
    case 8: minRecLen = 38; classOffset = 16; maskClass5Bit = false; rgbOffset = 30; break;
    default:
        out.error = QStringLiteral("Неподдерживаемый LAS Point Data Record Format: %1 (поддерживаются 0..3, 6..8).").arg(pdrf);
        return false;
    }
    out.lasPointFormat = pdrf;

    if (headerSize < 227 || offsetToPoints < headerSize || static_cast<qint64>(offsetToPoints) > fileSize) {
        out.error = QStringLiteral("Некорректное смещение к точкам в заголовке LAS (%1).").arg(offsetToPoints);
        return false;
    }
    if (recordLen < minRecLen) {
        out.error = QStringLiteral("Длина записи точки LAS (%1 байт) меньше минимальной для PDRF %2 (%3 байт).")
                        .arg(recordLen).arg(pdrf).arg(minRecLen);
        return false;
    }
    if (pointCount == 0) {
        out.error = QStringLiteral("LAS-файл не содержит ни одной точки.");
        return false;
    }
    const std::uint64_t requiredBytes = static_cast<std::uint64_t>(offsetToPoints)
                                      + pointCount * static_cast<std::uint64_t>(recordLen);
    if (requiredBytes > static_cast<std::uint64_t>(fileSize)) {
        out.error = QStringLiteral("LAS-файл усечён: требуется %1 байт для %2 точек, доступно %3 байт.")
                        .arg(requiredBytes).arg(pointCount).arg(fileSize);
        return false;
    }

    const double scaleX = readLe<double>(h + 131);
    const double scaleY = readLe<double>(h + 139);
    const double scaleZ = readLe<double>(h + 147);
    const double offX = readLe<double>(h + 155);
    const double offY = readLe<double>(h + 163);
    const double offZ = readLe<double>(h + 171);
    const double hdrMinX = readLe<double>(h + 187);
    const double hdrMinY = readLe<double>(h + 203);

    if (!std::isfinite(scaleX) || !std::isfinite(scaleY) || !std::isfinite(scaleZ) ||
        scaleX == 0.0 || scaleY == 0.0 || scaleZ == 0.0 ||
        !std::isfinite(offX) || !std::isfinite(offY) || !std::isfinite(offZ)) {
        out.error = QStringLiteral("Некорректные коэффициенты масштабирования или смещения в заголовке LAS.");
        return false;
    }

    if (opts.autoOriginShift && std::isfinite(hdrMinX) && std::isfinite(hdrMinY)) {
        const double mx = hdrMinX * opts.coordScaleToMeters;
        const double my = hdrMinY * opts.coordScaleToMeters;
        if (std::hypot(mx, my) >= opts.originShiftThresholdM) {
            ingestor.presetOriginShift(std::floor(mx), std::floor(my), 0.0);
        }
    }

    if (!file.seek(offsetToPoints)) {
        out.error = QStringLiteral("Не удалось перейти к началу блока точек LAS.");
        return false;
    }

    // Stream points in 4 MB chunks (zero full-file RAM load)
    constexpr std::size_t kChunkBytes = 4 * 1024 * 1024;
    const std::uint64_t chunkRecords = qMax<std::uint64_t>(1ULL, kChunkBytes / recordLen);
    std::vector<char> buf(static_cast<std::size_t>(chunkRecords) * recordLen);

    std::uint64_t remaining = pointCount;
    while (remaining > 0) {
        if (AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Загрузка облака точек остановлена пользователем.");
            return false;
        }
        const std::uint64_t batch = qMin(remaining, chunkRecords);
        const qint64 wantBytes = static_cast<qint64>(batch * recordLen);
        const qint64 gotBytes = file.read(buf.data(), wantBytes);
        if (gotBytes != wantBytes) {
            out.error = QStringLiteral("Ошибка потокового чтения точек LAS (усечённый поток данных).");
            return false;
        }
        for (std::uint64_t i = 0; i < batch; ++i) {
            const char *rec = buf.data() + static_cast<std::size_t>(i * recordLen);
            const std::int32_t rx = readLe<std::int32_t>(rec);
            const std::int32_t ry = readLe<std::int32_t>(rec + 4);
            const std::int32_t rz = readLe<std::int32_t>(rec + 8);
            const double wx = static_cast<double>(rx) * scaleX + offX;
            const double wy = static_cast<double>(ry) * scaleY + offY;
            const double wz = static_cast<double>(rz) * scaleZ + offZ;

            std::uint8_t cls = static_cast<std::uint8_t>(rec[classOffset]);
            if (maskClass5Bit) cls &= 0x1Fu;

            bool hasRgb = false;
            std::uint8_t cr = 0, cg = 0, cb = 0;
            if (rgbOffset >= 0 && rgbOffset + 6 <= recordLen) {
                hasRgb = true;
                cr = normalizeLasColorChannel(readLe<std::uint16_t>(rec + rgbOffset));
                cg = normalizeLasColorChannel(readLe<std::uint16_t>(rec + rgbOffset + 2));
                cb = normalizeLasColorChannel(readLe<std::uint16_t>(rec + rgbOffset + 4));
            }
            if (!ingestor.addPoint(wx, wy, wz, cls, hasRgb, cr, cg, cb)) {
                return true;
            }
        }
        remaining -= batch;
    }
    return true;
}

bool parseTextCloudFile(QFile &file,
                        bool isPts,
                        StreamingPointIngestor &ingestor,
                        AiPointCloudData &out)
{
    std::uint64_t lineNo = 0;
    bool checkedPtsCountLine = !isPts;
    while (!file.atEnd()) {
        if ((lineNo & 4095ULL) == 0ULL && AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Загрузка облака точек остановлена пользователем.");
            return false;
        }
        const QByteArray raw = file.readLine();
        ++lineNo;
        const QString line = QString::fromUtf8(raw).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1String("//"))) {
            continue;
        }

        // Normalize comma/semicolon separators
        QString norm = line;
        norm.replace(QLatin1Char(','), QLatin1Char(' '));
        norm.replace(QLatin1Char(';'), QLatin1Char(' '));
        const QStringList toks = norm.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (!checkedPtsCountLine) {
            checkedPtsCountLine = true;
            if (toks.size() == 1) {
                bool okInt = false;
                toks.first().toLongLong(&okInt);
                if (okInt) continue; // Skip PTS header point count line
            }
        }
        if (toks.size() < 3) continue;

        bool okX = false, okY = false, okZ = false;
        const double wx = toks.at(0).toDouble(&okX);
        const double wy = toks.at(1).toDouble(&okY);
        const double wz = toks.at(2).toDouble(&okZ);
        if (!okX || !okY || !okZ) continue;

        bool hasRgb = false;
        std::uint8_t cr = 0, cg = 0, cb = 0;
        if (toks.size() >= 7) {
            // PTS: X Y Z intensity R G B
            bool o1 = false, o2 = false, o3 = false;
            const int r = toks.at(4).toInt(&o1);
            const int g = toks.at(5).toInt(&o2);
            const int b = toks.at(6).toInt(&o3);
            if (o1 && o2 && o3) {
                hasRgb = true;
                cr = static_cast<std::uint8_t>(qBound(0, r, 255));
                cg = static_cast<std::uint8_t>(qBound(0, g, 255));
                cb = static_cast<std::uint8_t>(qBound(0, b, 255));
            }
        } else if (toks.size() == 6) {
            // XYZ RGB
            bool o1 = false, o2 = false, o3 = false;
            const int r = toks.at(3).toInt(&o1);
            const int g = toks.at(4).toInt(&o2);
            const int b = toks.at(5).toInt(&o3);
            if (o1 && o2 && o3) {
                hasRgb = true;
                cr = static_cast<std::uint8_t>(qBound(0, r, 255));
                cg = static_cast<std::uint8_t>(qBound(0, g, 255));
                cb = static_cast<std::uint8_t>(qBound(0, b, 255));
            }
        }

        if (!ingestor.addPoint(wx, wy, wz, 0, hasRgb, cr, cg, cb)) {
            break;
        }
    }
    return true;
}

enum class PlyScalarType { Invalid, Int8, Uint8, Int16, Uint16, Int32, Uint32, Float32, Float64 };

PlyScalarType parsePlyType(const QString &t)
{
    const QString s = t.toLower();
    if (s == QLatin1String("char") || s == QLatin1String("int8")) return PlyScalarType::Int8;
    if (s == QLatin1String("uchar") || s == QLatin1String("uint8")) return PlyScalarType::Uint8;
    if (s == QLatin1String("short") || s == QLatin1String("int16")) return PlyScalarType::Int16;
    if (s == QLatin1String("ushort") || s == QLatin1String("uint16")) return PlyScalarType::Uint16;
    if (s == QLatin1String("int") || s == QLatin1String("int32")) return PlyScalarType::Int32;
    if (s == QLatin1String("uint") || s == QLatin1String("uint32")) return PlyScalarType::Uint32;
    if (s == QLatin1String("float") || s == QLatin1String("float32")) return PlyScalarType::Float32;
    if (s == QLatin1String("double") || s == QLatin1String("float64")) return PlyScalarType::Float64;
    return PlyScalarType::Invalid;
}

int plyTypeSize(PlyScalarType t)
{
    switch (t) {
    case PlyScalarType::Int8:
    case PlyScalarType::Uint8: return 1;
    case PlyScalarType::Int16:
    case PlyScalarType::Uint16: return 2;
    case PlyScalarType::Int32:
    case PlyScalarType::Uint32:
    case PlyScalarType::Float32: return 4;
    case PlyScalarType::Float64: return 8;
    default: return 0;
    }
}

double readPlyScalarLe(const char *p, PlyScalarType t)
{
    switch (t) {
    case PlyScalarType::Int8:    return static_cast<double>(readLe<std::int8_t>(p));
    case PlyScalarType::Uint8:   return static_cast<double>(readLe<std::uint8_t>(p));
    case PlyScalarType::Int16:   return static_cast<double>(readLe<std::int16_t>(p));
    case PlyScalarType::Uint16:  return static_cast<double>(readLe<std::uint16_t>(p));
    case PlyScalarType::Int32:   return static_cast<double>(readLe<std::int32_t>(p));
    case PlyScalarType::Uint32:  return static_cast<double>(readLe<std::uint32_t>(p));
    case PlyScalarType::Float32: return static_cast<double>(readLe<float>(p));
    case PlyScalarType::Float64: return readLe<double>(p);
    default: return 0.0;
    }
}

bool parsePlyFile(QFile &file,
                  StreamingPointIngestor &ingestor,
                  AiPointCloudData &out)
{
    const QString firstLine = QString::fromUtf8(file.readLine()).trimmed();
    if (firstLine != QLatin1String("ply")) {
        out.error = QStringLiteral("Некорректный заголовок PLY (первая строка должна быть 'ply').");
        return false;
    }

    enum class PlyFormat { Unknown, Ascii, BinaryLE };
    PlyFormat fmt = PlyFormat::Unknown;

    struct PlyProp {
        QString name;
        PlyScalarType type = PlyScalarType::Invalid;
        int offset = 0;
        int size = 0;
    };
    QList<PlyProp> vertexProps;
    std::uint64_t vertexCount = 0;
    bool inVertexElement = false;
    bool foundVertexElement = false;
    bool foundEndHeader = false;
    int vertexRecordSize = 0;

    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1String("comment "))) continue;
        if (line == QLatin1String("end_header")) {
            foundEndHeader = true;
            break;
        }
        const QStringList toks = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (toks.isEmpty()) continue;

        if (toks.first() == QLatin1String("format") && toks.size() >= 2) {
            if (toks.at(1) == QLatin1String("ascii")) fmt = PlyFormat::Ascii;
            else if (toks.at(1) == QLatin1String("binary_little_endian")) fmt = PlyFormat::BinaryLE;
            else {
                out.error = QStringLiteral("Неподдерживаемый формат PLY: %1 (поддерживаются ascii и binary_little_endian).")
                                .arg(toks.at(1));
                return false;
            }
        } else if (toks.first() == QLatin1String("element") && toks.size() >= 3) {
            if (toks.at(1) == QLatin1String("vertex")) {
                bool ok = false;
                vertexCount = toks.at(2).toULongLong(&ok);
                if (!ok) {
                    out.error = QStringLiteral("Некорректное число вершин в заголовке PLY.");
                    return false;
                }
                inVertexElement = true;
                foundVertexElement = true;
            } else {
                inVertexElement = false;
            }
        } else if (toks.first() == QLatin1String("property") && inVertexElement) {
            if (toks.size() < 3 || toks.at(1) == QLatin1String("list")) {
                out.error = QStringLiteral("Свойства-списки внутри element vertex PLY не поддерживаются.");
                return false;
            }
            const PlyScalarType pt = parsePlyType(toks.at(1));
            if (pt == PlyScalarType::Invalid) {
                out.error = QStringLiteral("Неизвестный тип свойства PLY: %1").arg(toks.at(1));
                return false;
            }
            PlyProp p;
            p.name = toks.at(2).toLower();
            p.type = pt;
            p.offset = vertexRecordSize;
            p.size = plyTypeSize(pt);
            vertexRecordSize += p.size;
            vertexProps.append(p);
        }
    }

    if (!foundEndHeader || fmt == PlyFormat::Unknown || !foundVertexElement || vertexCount == 0) {
        out.error = QStringLiteral("Повреждённый или неполный заголовок PLY.");
        return false;
    }

    int idxX = -1, idxY = -1, idxZ = -1, idxR = -1, idxG = -1, idxB = -1, idxCls = -1;
    for (int i = 0; i < vertexProps.size(); ++i) {
        const QString &n = vertexProps.at(i).name;
        if (n == QLatin1String("x")) idxX = i;
        else if (n == QLatin1String("y")) idxY = i;
        else if (n == QLatin1String("z")) idxZ = i;
        else if (n == QLatin1String("red") || n == QLatin1String("r")) idxR = i;
        else if (n == QLatin1String("green") || n == QLatin1String("g")) idxG = i;
        else if (n == QLatin1String("blue") || n == QLatin1String("b")) idxB = i;
        else if (n == QLatin1String("classification") || n == QLatin1String("scalar_classification")) idxCls = i;
    }
    if (idxX < 0 || idxY < 0 || idxZ < 0) {
        out.error = QStringLiteral("В секции vertex PLY отсутствуют обязательные координаты x, y, z.");
        return false;
    }

    if (fmt == PlyFormat::Ascii) {
        std::uint64_t readCount = 0;
        while (readCount < vertexCount && !file.atEnd()) {
            if ((readCount & 4095ULL) == 0ULL && AiToolCancellation::isCancelled()) {
                out.error = QStringLiteral("Загрузка облака точек остановлена пользователем.");
                return false;
            }
            const QString line = QString::fromUtf8(file.readLine()).trimmed();
            if (line.isEmpty()) continue;
            const QStringList toks = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (toks.size() < vertexProps.size()) {
                out.error = QStringLiteral("Усечённая строка вершины в ASCII PLY на вершине #%1.").arg(readCount);
                return false;
            }
            bool ox = false, oy = false, oz = false;
            const double wx = toks.at(idxX).toDouble(&ox);
            const double wy = toks.at(idxY).toDouble(&oy);
            const double wz = toks.at(idxZ).toDouble(&oz);
            if (!ox || !oy || !oz) {
                out.error = QStringLiteral("Некорректные координаты в ASCII PLY на вершине #%1.").arg(readCount);
                return false;
            }
            const bool hasRgb = (idxR >= 0 && idxG >= 0 && idxB >= 0);
            const std::uint8_t cr = hasRgb ? static_cast<std::uint8_t>(qBound(0, toks.at(idxR).toInt(), 255)) : 0;
            const std::uint8_t cg = hasRgb ? static_cast<std::uint8_t>(qBound(0, toks.at(idxG).toInt(), 255)) : 0;
            const std::uint8_t cb = hasRgb ? static_cast<std::uint8_t>(qBound(0, toks.at(idxB).toInt(), 255)) : 0;
            const std::uint8_t cls = (idxCls >= 0) ? static_cast<std::uint8_t>(qBound(0, toks.at(idxCls).toInt(), 255)) : 0;
            ++readCount;
            if (!ingestor.addPoint(wx, wy, wz, cls, hasRgb, cr, cg, cb)) {
                return true;
            }
        }
        if (readCount < vertexCount) {
            out.error = QStringLiteral("ASCII PLY усечён: заявлено %1 вершин, прочитано %2.")
                            .arg(vertexCount).arg(readCount);
            return false;
        }
        return true;
    }

    // Binary little-endian streaming read
    const qint64 remainingBytes = file.size() - file.pos();
    const std::uint64_t requiredBytes = vertexCount * static_cast<std::uint64_t>(vertexRecordSize);
    if (static_cast<std::uint64_t>(qMax<qint64>(0, remainingBytes)) < requiredBytes) {
        out.error = QStringLiteral("Бинарный PLY усечён: требуется %1 байт для %2 вершин, доступно %3.")
                        .arg(requiredBytes).arg(vertexCount).arg(remainingBytes);
        return false;
    }

    constexpr std::size_t kChunkBytes = 4 * 1024 * 1024;
    const std::uint64_t chunkVerts = qMax<std::uint64_t>(1ULL, kChunkBytes / static_cast<std::size_t>(vertexRecordSize));
    std::vector<char> buf(static_cast<std::size_t>(chunkVerts) * static_cast<std::size_t>(vertexRecordSize));

    const PlyProp &px = vertexProps.at(idxX);
    const PlyProp &py = vertexProps.at(idxY);
    const PlyProp &pz = vertexProps.at(idxZ);
    const bool hasRgb = (idxR >= 0 && idxG >= 0 && idxB >= 0);

    std::uint64_t rem = vertexCount;
    while (rem > 0) {
        if (AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Загрузка облака точек остановлена пользователем.");
            return false;
        }
        const std::uint64_t batch = qMin(rem, chunkVerts);
        const qint64 want = static_cast<qint64>(batch * static_cast<std::uint64_t>(vertexRecordSize));
        if (file.read(buf.data(), want) != want) {
            out.error = QStringLiteral("Ошибка потокового чтения бинарного PLY.");
            return false;
        }
        for (std::uint64_t i = 0; i < batch; ++i) {
            const char *rec = buf.data() + static_cast<std::size_t>(i * static_cast<std::uint64_t>(vertexRecordSize));
            const double wx = readPlyScalarLe(rec + px.offset, px.type);
            const double wy = readPlyScalarLe(rec + py.offset, py.type);
            const double wz = readPlyScalarLe(rec + pz.offset, pz.type);
            std::uint8_t cr = 0, cg = 0, cb = 0;
            if (hasRgb) {
                const PlyProp &pr = vertexProps.at(idxR);
                const PlyProp &pg = vertexProps.at(idxG);
                const PlyProp &pb = vertexProps.at(idxB);
                cr = static_cast<std::uint8_t>(qBound(0, static_cast<int>(std::lround(readPlyScalarLe(rec + pr.offset, pr.type))), 255));
                cg = static_cast<std::uint8_t>(qBound(0, static_cast<int>(std::lround(readPlyScalarLe(rec + pg.offset, pg.type))), 255));
                cb = static_cast<std::uint8_t>(qBound(0, static_cast<int>(std::lround(readPlyScalarLe(rec + pb.offset, pb.type))), 255));
            }
            const std::uint8_t cls = (idxCls >= 0)
                ? static_cast<std::uint8_t>(qBound(0, static_cast<int>(std::lround(readPlyScalarLe(rec + vertexProps.at(idxCls).offset, vertexProps.at(idxCls).type))), 255))
                : 0;
            if (!ingestor.addPoint(wx, wy, wz, cls, hasRgb, cr, cg, cb)) {
                return true;
            }
        }
        rem -= batch;
    }
    return true;
}

/// Fast O(N) 3D spatial-hash radius outlier removal.
/// Drops isolated floating noise points that have fewer than minNeighbors within radiusM.
int removeSpatialOutliers(std::vector<AiPointCloudPoint> &points,
                          double radiusM,
                          int minNeighbors,
                          bool *cancelledOut = nullptr)
{
    if (cancelledOut) *cancelledOut = false;
    if (points.size() < static_cast<std::size_t>(minNeighbors + 1) || radiusM <= 1e-6 || minNeighbors <= 0) {
        return 0;
    }

    const double invCell = 1.0 / radiusM;
    const double r2 = radiusM * radiusM;

    std::unordered_map<VoxelKey, std::vector<std::size_t>, VoxelKeyHash> grid;
    grid.reserve(points.size() / 2 + 64);

    for (std::size_t i = 0; i < points.size(); ++i) {
        if ((i & 16383u) == 0u && AiToolCancellation::isCancelled()) {
            if (cancelledOut) *cancelledOut = true;
            return 0;
        }
        const auto &p = points[i];
        const VoxelKey key{
            static_cast<std::int32_t>(std::floor(p.x * invCell)),
            static_cast<std::int32_t>(std::floor(p.y * invCell)),
            static_cast<std::int32_t>(std::floor(p.z * invCell))
        };
        grid[key].push_back(i);
    }

    std::vector<AiPointCloudPoint> filtered;
    filtered.reserve(points.size());
    int removed = 0;

    for (std::size_t i = 0; i < points.size(); ++i) {
        if ((i & 8191u) == 0u && AiToolCancellation::isCancelled()) {
            if (cancelledOut) *cancelledOut = true;
            return 0;
        }
        const auto &p = points[i];
        const std::int32_t cx = static_cast<std::int32_t>(std::floor(p.x * invCell));
        const std::int32_t cy = static_cast<std::int32_t>(std::floor(p.y * invCell));
        const std::int32_t cz = static_cast<std::int32_t>(std::floor(p.z * invCell));

        int neighbors = 0;
        for (std::int32_t dz = -1; dz <= 1 && neighbors < minNeighbors; ++dz) {
            for (std::int32_t dy = -1; dy <= 1 && neighbors < minNeighbors; ++dy) {
                for (std::int32_t dx = -1; dx <= 1 && neighbors < minNeighbors; ++dx) {
                    const auto it = grid.find(VoxelKey{cx + dx, cy + dy, cz + dz});
                    if (it == grid.end()) continue;
                    for (std::size_t j : it->second) {
                        if (j == i) continue;
                        const auto &q = points[j];
                        const double ddx = p.x - q.x;
                        const double ddy = p.y - q.y;
                        const double ddz = p.z - q.z;
                        if (ddx * ddx + ddy * ddy + ddz * ddz <= r2) {
                            ++neighbors;
                            if (neighbors >= minNeighbors) break;
                        }
                    }
                }
            }
        }
        if (neighbors >= minNeighbors) {
            filtered.push_back(p);
        } else {
            ++removed;
        }
    }

    points.swap(filtered);
    return removed;
}

/// Detects horizontal slab planes (floors, intermediate slabs, ceilings) via XY-area-weighted
/// Z-histogram peaks so broad horizontal planes dominate over dense narrow vertical walls.
void detectHorizontalPlanesZ(AiPointCloudData &cloud, double binSizeM)
{
    cloud.detectedHorizontalPlanesZ.clear();
    cloud.hasFloorPlane = false;
    cloud.hasCeilingPlane = false;
    cloud.floorZ = cloud.minZ;
    cloud.ceilingZ = cloud.maxZ;

    if (cloud.points.size() < 20) return;
    const double zSpan = cloud.maxZ - cloud.minZ;
    if (zSpan < 0.1) {
        cloud.detectedHorizontalPlanesZ.append(0.5 * (cloud.minZ + cloud.maxZ));
        cloud.hasFloorPlane = true;
        cloud.floorZ = cloud.detectedHorizontalPlanesZ.first();
        return;
    }

    const double bin = qBound(0.01, binSizeM, 0.10);
    const int numBins = qBound(4, static_cast<int>(std::ceil(zSpan / bin)) + 1, 20000);
    const double invBin = 1.0 / bin;
    const double invCellXY = 1.0 / 0.10; // 10cm x 10cm horizontal footprint cells

    // Count unique XY cells occupied per Z bin (measures horizontal area, not just raw density)
    std::vector<std::unordered_set<std::uint64_t>> xyCellsPerBin(static_cast<std::size_t>(numBins));
    std::unordered_set<std::uint64_t> totalXyCells;
    totalXyCells.reserve(4096);

    for (const auto &p : cloud.points) {
        const int zb = qBound(0, static_cast<int>(std::floor((p.z - cloud.minZ) * invBin)), numBins - 1);
        const std::uint32_t ix = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(p.x * invCellXY)));
        const std::uint32_t iy = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(p.y * invCellXY)));
        const std::uint64_t xyKey = (static_cast<std::uint64_t>(ix) << 32) | static_cast<std::uint64_t>(iy);
        xyCellsPerBin[static_cast<std::size_t>(zb)].insert(xyKey);
        totalXyCells.insert(xyKey);
    }

    const double totalFootprint = static_cast<double>(qMax<std::size_t>(1, totalXyCells.size()));
    std::vector<double> hist(static_cast<std::size_t>(numBins), 0.0);
    for (int i = 0; i < numBins; ++i) {
        hist[static_cast<std::size_t>(i)] = static_cast<double>(xyCellsPerBin[static_cast<std::size_t>(i)].size());
    }

    // Smooth lightly with [0.2, 0.6, 0.2] to merge slight floor tilt across adjacent 2cm bins
    std::vector<double> smooth(static_cast<std::size_t>(numBins), 0.0);
    double maxPeak = 0.0;
    for (int i = 0; i < numBins; ++i) {
        const double l = (i > 0) ? hist[static_cast<std::size_t>(i - 1)] : hist[static_cast<std::size_t>(i)];
        const double c = hist[static_cast<std::size_t>(i)];
        const double r = (i + 1 < numBins) ? hist[static_cast<std::size_t>(i + 1)] : hist[static_cast<std::size_t>(i)];
        smooth[static_cast<std::size_t>(i)] = 0.2 * l + 0.6 * c + 0.2 * r;
        maxPeak = qMax(maxPeak, smooth[static_cast<std::size_t>(i)]);
    }

    if (maxPeak < 3.0) return;

    const double threshold = qMax(maxPeak * 0.28, totalFootprint * 0.18);
    struct Peak { int bin; double score; };
    std::vector<Peak> peaks;
    for (int i = 0; i < numBins; ++i) {
        const double v = smooth[static_cast<std::size_t>(i)];
        if (v < threshold) continue;
        const bool geLeft = (i == 0) || (v >= smooth[static_cast<std::size_t>(i - 1)]);
        const bool gtRight = (i + 1 == numBins) || (v > smooth[static_cast<std::size_t>(i + 1)]);
        if (geLeft && gtRight) {
            peaks.push_back(Peak{i, v});
        }
    }

    // Non-maximum suppression with 0.45 m minimum vertical separation between distinct slabs
    std::sort(peaks.begin(), peaks.end(), [](const Peak &a, const Peak &b) {
        return a.score > b.score;
    });
    const int minSepBins = qMax(1, static_cast<int>(std::lround(0.45 / bin)));
    std::vector<int> acceptedBins;
    for (const Peak &pk : peaks) {
        bool tooClose = false;
        for (int b : acceptedBins) {
            if (std::abs(pk.bin - b) < minSepBins) {
                tooClose = true;
                break;
            }
        }
        if (!tooClose) acceptedBins.push_back(pk.bin);
    }
    std::sort(acceptedBins.begin(), acceptedBins.end());

    // Refine each plane elevation as the mean Z of points within +-0.05 m of the peak bin
    for (int b : acceptedBins) {
        const double approxZ = cloud.minZ + (static_cast<double>(b) + 0.5) * bin;
        double sumZ = 0.0;
        int cnt = 0;
        for (const auto &p : cloud.points) {
            if (std::fabs(p.z - approxZ) <= 0.05) {
                sumZ += p.z;
                ++cnt;
            }
        }
        const double refinedZ = (cnt > 0) ? (sumZ / cnt) : approxZ;
        cloud.detectedHorizontalPlanesZ.append(refinedZ);
    }

    if (!cloud.detectedHorizontalPlanesZ.isEmpty()) {
        cloud.hasFloorPlane = true;
        cloud.floorZ = cloud.detectedHorizontalPlanesZ.first();
        if (cloud.detectedHorizontalPlanesZ.size() >= 2) {
            const double topZ = cloud.detectedHorizontalPlanesZ.last();
            if (topZ - cloud.floorZ >= 1.5) {
                cloud.hasCeilingPlane = true;
                cloud.ceilingZ = topZ;
            }
        }
    }
}

void recomputeBounds(AiPointCloudData &cloud)
{
    if (cloud.points.empty()) {
        cloud.minX = cloud.maxX = cloud.minY = cloud.maxY = cloud.minZ = cloud.maxZ = 0.0;
        return;
    }
    double x0 = std::numeric_limits<double>::infinity();
    double y0 = std::numeric_limits<double>::infinity();
    double z0 = std::numeric_limits<double>::infinity();
    double x1 = -std::numeric_limits<double>::infinity();
    double y1 = -std::numeric_limits<double>::infinity();
    double z1 = -std::numeric_limits<double>::infinity();
    for (const auto &p : cloud.points) {
        x0 = qMin(x0, p.x); x1 = qMax(x1, p.x);
        y0 = qMin(y0, p.y); y1 = qMax(y1, p.y);
        z0 = qMin(z0, p.z); z1 = qMax(z1, p.z);
    }
    cloud.minX = x0; cloud.maxX = x1;
    cloud.minY = y0; cloud.maxY = y1;
    cloud.minZ = z0; cloud.maxZ = z1;
}

} // namespace

QJsonObject AiPointCloudData::statsJson() const
{
    QJsonArray planesArr;
    for (double z : detectedHorizontalPlanesZ) planesArr.append(z);
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("format"), format},
        {QStringLiteral("las_version"), lasVersionMajor > 0 ? QStringLiteral("%1.%2").arg(lasVersionMajor).arg(lasVersionMinor) : QString()},
        {QStringLiteral("las_point_format"), lasPointFormat},
        {QStringLiteral("raw_point_count"), static_cast<qint64>(rawPointCount)},
        {QStringLiteral("voxel_point_count"), voxelPointCount},
        {QStringLiteral("retained_point_count"), static_cast<qint64>(points.size())},
        {QStringLiteral("outliers_removed"), outliersRemoved},
        {QStringLiteral("has_rgb"), hasRgb},
        {QStringLiteral("has_classification"), hasClassification},
        {QStringLiteral("origin_shift_m"), QJsonArray{originShiftX, originShiftY, originShiftZ}},
        {QStringLiteral("bounds_local_m"), QJsonArray{minX, minY, minZ, maxX, maxY, maxZ}},
        {QStringLiteral("detected_horizontal_planes_z"), planesArr},
        {QStringLiteral("has_floor_plane"), hasFloorPlane},
        {QStringLiteral("floor_z_m"), floorZ},
        {QStringLiteral("has_ceiling_plane"), hasCeilingPlane},
        {QStringLiteral("ceiling_z_m"), ceilingZ},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
}

QJsonObject AiPointCloudSliceResult::statsJson() const
{
    QJsonArray planesArr;
    for (double z : detectedHorizontalPlanesZ) planesArr.append(z);
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("mode"), mode == AiPointCloudSliceOptions::Mode::HorizontalPlan
                                     ? QStringLiteral("horizontal_plan")
                                     : QStringLiteral("vertical_profile")},
        {QStringLiteral("slice_height_m"), sliceHeightM},
        {QStringLiteral("slice_thickness_m"), sliceThicknessM},
        {QStringLiteral("origin_shift_m"), QJsonArray{originShiftX, originShiftY, originShiftZ}},
        {QStringLiteral("slice_points_count"), slicePoints2D.size()},
        {QStringLiteral("extracted_segments_count"), extractedSegments.size()},
        {QStringLiteral("wall_centerlines_count"), wallCenterlines.size()},
        {QStringLiteral("detected_horizontal_planes_z"), planesArr},
        {QStringLiteral("bounds_2d_m"), QJsonArray{
             bounds2DM.left(), bounds2DM.top(), bounds2DM.right(), bounds2DM.bottom()}},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
}

bool AiPointCloudSlicer::loadPointCloud(const QString &filePath,
                                        const AiPointCloudLoadOptions &options,
                                        AiPointCloudData &out)
{
    out = AiPointCloudData{};
    out.sourcePath = filePath;

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Загрузка облака точек остановлена пользователем.");
        return false;
    }
    if (!QFileInfo(filePath).isFile()) {
        out.error = QStringLiteral("Файл облака точек не найден: %1").arg(filePath);
        return false;
    }
    if (!(options.coordScaleToMeters > 0.0) || options.voxelSizeM < 0.0) {
        out.error = QStringLiteral("Некорректные параметры загрузки облака точек (coordScaleToMeters / voxelSizeM).");
        return false;
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        out.error = QStringLiteral("Не удалось открыть файл облака точек: %1").arg(filePath);
        return false;
    }

    const QString ext = QFileInfo(filePath).suffix().trimmed().toLower();
    out.format = ext;

    StreamingPointIngestor ingestor(options);
    bool parsed = false;
    if (ext == QLatin1String("las")) {
        parsed = parseLasFile(file, options, ingestor, out);
    } else if (ext == QLatin1String("ply")) {
        parsed = parsePlyFile(file, ingestor, out);
    } else if (ext == QLatin1String("xyz") || ext == QLatin1String("txt")) {
        out.format = QStringLiteral("xyz");
        parsed = parseTextCloudFile(file, false, ingestor, out);
    } else if (ext == QLatin1String("pts")) {
        parsed = parseTextCloudFile(file, true, ingestor, out);
    } else {
        out.error = QStringLiteral("Неподдерживаемый формат облака точек '.%1' (поддерживаются .las, .ply, .xyz, .pts).").arg(ext);
        return false;
    }
    file.close();

    if (!parsed) {
        return false;
    }

    ingestor.finalize(out);
    if (out.points.empty()) {
        out.error = QStringLiteral("Файл облака точек не содержит корректных 3D-точек.");
        return false;
    }

    if (options.enableOutlierRemoval && options.outlierMinNeighbors > 0) {
        bool cancelled = false;
        out.outliersRemoved = removeSpatialOutliers(out.points, options.outlierRadiusM, options.outlierMinNeighbors, &cancelled);
        if (cancelled) {
            out.error = QStringLiteral("Фильтрация облака точек остановлена пользователем.");
            return false;
        }
        if (out.points.empty()) {
            out.error = QStringLiteral("После фильтрации шумовых выбросов в облаке не осталось точек.");
            return false;
        }
    }

    recomputeBounds(out);

    if (options.detectHorizontalPlanes) {
        detectHorizontalPlanesZ(out, options.planeHistBinM);
    }

    out.ok = true;
    return true;
}

bool AiPointCloudSlicer::extractSlice(const AiPointCloudData &cloud,
                                      const AiPointCloudSliceOptions &options,
                                      AiPointCloudSliceResult &out)
{
    Q_UNUSED(cloud)
    Q_UNUSED(options)
    out = AiPointCloudSliceResult{};
    out.error = QStringLiteral("Нарезка облака точек будет реализована в W5-2-05.");
    return false;
}

bool AiPointCloudSlicer::writeSliceDxf(const AiPointCloudSliceResult &slice,
                                       const QString &dxfPath,
                                       bool allowOverwrite,
                                       int maxSamplePoints,
                                       bool includeElevationGrid,
                                       QString *errOut)
{
    Q_UNUSED(slice)
    Q_UNUSED(dxfPath)
    Q_UNUSED(allowOverwrite)
    Q_UNUSED(maxSamplePoints)
    Q_UNUSED(includeElevationGrid)
    if (errOut) *errOut = QStringLiteral("Экспорт DXF облака точек будет реализован в W5-2-05.");
    return false;
}

bool AiPointCloudSlicer::renderSlicePreviewPng(const AiPointCloudSliceResult &slice,
                                               const QString &pngPath,
                                               int widthPx,
                                               int heightPx,
                                               bool allowOverwrite,
                                               QString *errOut)
{
    Q_UNUSED(slice)
    Q_UNUSED(pngPath)
    Q_UNUSED(widthPx)
    Q_UNUSED(heightPx)
    Q_UNUSED(allowOverwrite)
    if (errOut) *errOut = QStringLiteral("Рендер PNG облака точек будет реализован в W5-2-05.");
    return false;
}
