#include "AiPointCloudSlicer.h"

#include "AiFileBoundaryPolicy.h"
#include "AiToolCancellation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QJsonArray>
#include <QLineF>
#include <QPainter>
#include <QPen>
#include <QSet>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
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
        {QStringLiteral("building_rotation_deg"), dominantAxisDeg},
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

namespace {

double pcAngleDeg180(const QPointF &a, const QPointF &b)
{
    double deg = qRadiansToDegrees(std::atan2(b.y() - a.y(), b.x() - a.x()));
    if (deg < 0.0) deg += 180.0;
    if (deg >= 180.0 - 1e-9) deg = 0.0;
    return deg;
}

double pcAngleDiff180(double a, double b)
{
    double d = std::fabs(a - b);
    if (d > 90.0) d = 180.0 - d;
    return d;
}

/// Fits a 2D line via exact PCA / total least squares on the given points.
/// Returns unit direction (dirX, dirY), centroid (mx, my), and RMS orthogonal error.
bool fitLine2DPca(const QList<QPointF> &pts,
                  const std::vector<int> &indices,
                  QPointF &centroidOut,
                  QPointF &dirOut,
                  double &rmsOut)
{
    if (indices.size() < 2) return false;
    double mx = 0.0, my = 0.0;
    for (int idx : indices) {
        mx += pts.at(idx).x();
        my += pts.at(idx).y();
    }
    const double inv = 1.0 / static_cast<double>(indices.size());
    mx *= inv;
    my *= inv;

    double sxx = 0.0, sxy = 0.0, syy = 0.0;
    for (int idx : indices) {
        const double dx = pts.at(idx).x() - mx;
        const double dy = pts.at(idx).y() - my;
        sxx += dx * dx;
        sxy += dx * dy;
        syy += dy * dy;
    }
    // Principal eigenvector of 2x2 symmetric covariance matrix
    const double theta = 0.5 * std::atan2(2.0 * sxy, sxx - syy);
    const QPointF dir(std::cos(theta), std::sin(theta));
    const QPointF nrm(-dir.y(), dir.x());

    double errSq = 0.0;
    for (int idx : indices) {
        const double d = (pts.at(idx).x() - mx) * nrm.x() + (pts.at(idx).y() - my) * nrm.y();
        errSq += d * d;
    }
    centroidOut = QPointF(mx, my);
    dirOut = dir;
    rmsOut = std::sqrt(errSq * inv);
    return true;
}

/// Rotation of the building in (-45, 45] deg: length-weighted mean direction of the walls modulo 90 deg.
/// Walls that run across the leading direction (bays, ramps) do not pull it.
double dominantAxisDeg(const QList<AiPointCloudSegment2D> &segs)
{
    double longest = 0.0;
    for (const AiPointCloudSegment2D &s : segs) longest = qMax(longest, QLineF(s.p1, s.p2).length());
    if (longest <= 0.0) return 0.0;

    auto fold = [](double deg) { // to (-45, 45]
        deg = std::fmod(deg, 90.0);
        if (deg > 45.0) deg -= 90.0;
        if (deg <= -45.0) deg += 90.0;
        return deg;
    };
    double best = 0.0, bestWeight = -1.0;
    for (const AiPointCloudSegment2D &ref : segs) {
        const double refAng = fold(pcAngleDeg180(ref.p1, ref.p2));
        double w = 0.0, sum = 0.0;
        for (const AiPointCloudSegment2D &s : segs) {
            const double len = QLineF(s.p1, s.p2).length();
            const double off = fold(pcAngleDeg180(s.p1, s.p2) - refAng);
            if (std::fabs(off) > 1.5) continue;
            // The angular error of a fitted wall falls with its length, hence the squared weight.
            w += len * len;
            sum += len * len * off;
        }
        if (w > bestWeight) {
            bestWeight = w;
            best = fold(refAng + sum / w);
        }
    }
    // A turn that moves the ends of the longest wall by less than a centimetre is scan noise.
    return 0.5 * longest * std::sin(qDegreesToRadians(std::fabs(best))) <= 0.01 ? 0.0 : best;
}

void regularizeAndStitchSliceSegments(QList<AiPointCloudSegment2D> &segs,
                                      const AiPointCloudSliceOptions &opts,
                                      double axisDeg)
{
    if (segs.isEmpty()) return;

    // 1. Orthogonal angle snapping to the building axes (within orthoSnapTolDeg and orthoSnapMaxShiftM)
    if (opts.regularizeOrthogonal && opts.orthoSnapTolDeg > 0.0) {
        for (AiPointCloudSegment2D &s : segs) {
            const double len = std::hypot(s.p2.x() - s.p1.x(), s.p2.y() - s.p1.y());
            if (len < 1e-6) continue;
            const double ang = pcAngleDeg180(s.p1, s.p2);
            const double axisA = std::fmod(axisDeg + 180.0, 180.0);
            const double axisB = std::fmod(axisDeg + 90.0, 180.0);
            const double snapTarget = pcAngleDiff180(ang, axisA) <= pcAngleDiff180(ang, axisB) ? axisA : axisB;
            const double turn = pcAngleDiff180(ang, snapTarget);
            if (turn <= opts.orthoSnapTolDeg &&
                0.5 * len * std::sin(qDegreesToRadians(turn)) <= opts.orthoSnapMaxShiftM) {
                const QPointF mid = 0.5 * (s.p1 + s.p2);
                const double rad = qDegreesToRadians(snapTarget);
                const QPointF dir(std::cos(rad), std::sin(rad));
                const double proj = (s.p2.x() - s.p1.x()) * dir.x() + (s.p2.y() - s.p1.y()) * dir.y();
                const double sign = (proj >= 0.0) ? 1.0 : -1.0;
                const QPointF half = dir * (0.5 * len * sign);
                s.p1 = mid - half;
                s.p2 = mid + half;
            }
        }
    }

    // 2. Collinear stitching across micro-gaps <= collinearMergeGapM (strictly preserves wider doorways!)
    if (opts.collinearMergeGapM > 0.0 && segs.size() > 1) {
        std::sort(segs.begin(), segs.end(), [](const AiPointCloudSegment2D &a, const AiPointCloudSegment2D &b) {
            return std::hypot(a.p2.x() - a.p1.x(), a.p2.y() - a.p1.y())
                 > std::hypot(b.p2.x() - b.p1.x(), b.p2.y() - b.p1.y());
        });
        std::vector<bool> used(static_cast<std::size_t>(segs.size()), false);
        QList<AiPointCloudSegment2D> merged;
        const double perpTol = qMax(0.05, opts.ransacInlierDistM * 1.8);

        for (int i = 0; i < segs.size(); ++i) {
            if (used[static_cast<std::size_t>(i)]) continue;
            used[static_cast<std::size_t>(i)] = true;

            const double refAng = pcAngleDeg180(segs[i].p1, segs[i].p2);
            const double rad = qDegreesToRadians(refAng);
            const QPointF dir(std::cos(rad), std::sin(rad));
            const QPointF nrm(-dir.y(), dir.x());
            const QPointF orig = 0.5 * (segs[i].p1 + segs[i].p2);

            struct Span { int idx; double t0; double t1; double po; };
            QList<Span> spans;
            auto addSpan = [&](int k) {
                const auto &s = segs.at(k);
                const double ta = (s.p1.x() - orig.x()) * dir.x() + (s.p1.y() - orig.y()) * dir.y();
                const double tb = (s.p2.x() - orig.x()) * dir.x() + (s.p2.y() - orig.y()) * dir.y();
                const QPointF mid = 0.5 * (s.p1 + s.p2);
                const double po = (mid.x() - orig.x()) * nrm.x() + (mid.y() - orig.y()) * nrm.y();
                spans.append(Span{k, qMin(ta, tb), qMax(ta, tb), po});
            };
            addSpan(i);

            for (int j = i + 1; j < segs.size(); ++j) {
                if (used[static_cast<std::size_t>(j)]) continue;
                if (pcAngleDiff180(pcAngleDeg180(segs[j].p1, segs[j].p2), refAng) > qMax(3.0, opts.orthoSnapTolDeg)) continue;
                const double d1 = std::fabs((segs[j].p1.x() - orig.x()) * nrm.x() + (segs[j].p1.y() - orig.y()) * nrm.y());
                const double d2 = std::fabs((segs[j].p2.x() - orig.x()) * nrm.x() + (segs[j].p2.y() - orig.y()) * nrm.y());
                if (d1 <= perpTol && d2 <= perpTol) {
                    addSpan(j);
                }
            }
            std::sort(spans.begin(), spans.end(), [](const Span &a, const Span &b) { return a.t0 < b.t0; });

            int s0 = 0;
            while (s0 < spans.size()) {
                int s1 = s0;
                double maxT = spans[s0].t1;
                while (s1 + 1 < spans.size() && (spans[s1 + 1].t0 - maxT) <= opts.collinearMergeGapM) {
                    ++s1;
                    maxT = qMax(maxT, spans[s1].t1);
                }
                double wSum = 0.0, poSum = 0.0, rmsSum = 0.0;
                int inliers = 0;
                double tMin = spans[s0].t0;
                double tMax = spans[s0].t1;
                for (int k = s0; k <= s1; ++k) {
                    used[static_cast<std::size_t>(spans[k].idx)] = true;
                    const auto &src = segs.at(spans[k].idx);
                    const double w = qMax(0.05, spans[k].t1 - spans[k].t0);
                    wSum += w;
                    poSum += spans[k].po * w;
                    rmsSum += src.rmsErrorM * w;
                    inliers += src.inlierCount;
                    tMin = qMin(tMin, spans[k].t0);
                    tMax = qMax(tMax, spans[k].t1);
                }
                AiPointCloudSegment2D m;
                const double avgPo = poSum / wSum;
                m.p1 = orig + dir * tMin + nrm * avgPo;
                m.p2 = orig + dir * tMax + nrm * avgPo;
                m.inlierCount = inliers;
                m.rmsErrorM = rmsSum / wSum;
                m.layer = segs[spans[s0].idx].layer;
                merged.append(m);
                s0 = s1 + 1;
            }
        }
        segs = merged;
    }

    // 3. Corner & T-junction snapping within cornerSnapDistM
    if (opts.cornerSnapDistM > 0.0 && segs.size() > 1) {
        auto intersectLines = [](const QPointF &a1, const QPointF &a2,
                                 const QPointF &b1, const QPointF &b2,
                                 QPointF &outPt) -> bool {
            const double x1 = a1.x(), y1 = a1.y(), x2 = a2.x(), y2 = a2.y();
            const double x3 = b1.x(), y3 = b1.y(), x4 = b2.x(), y4 = b2.y();
            const double den = (x1 - x2) * (y3 - y4) - (y1 - y2) * (x3 - x4);
            if (std::fabs(den) < 1e-8) return false;
            const double px = ((x1 * y2 - y1 * x2) * (x3 - x4) - (x1 - x2) * (x3 * y4 - y3 * x4)) / den;
            const double py = ((x1 * y2 - y1 * x2) * (y3 - y4) - (y1 - y2) * (x3 * y4 - y3 * x4)) / den;
            outPt = QPointF(px, py);
            return std::isfinite(px) && std::isfinite(py);
        };
        for (int i = 0; i < segs.size(); ++i) {
            for (int j = i + 1; j < segs.size(); ++j) {
                if (pcAngleDiff180(pcAngleDeg180(segs[i].p1, segs[i].p2),
                                   pcAngleDeg180(segs[j].p1, segs[j].p2)) < 20.0) continue;
                QPointF inter;
                if (!intersectLines(segs[i].p1, segs[i].p2, segs[j].p1, segs[j].p2, inter)) continue;
                const double di1 = std::hypot(segs[i].p1.x() - inter.x(), segs[i].p1.y() - inter.y());
                const double di2 = std::hypot(segs[i].p2.x() - inter.x(), segs[i].p2.y() - inter.y());
                const double dj1 = std::hypot(segs[j].p1.x() - inter.x(), segs[j].p1.y() - inter.y());
                const double dj2 = std::hypot(segs[j].p2.x() - inter.x(), segs[j].p2.y() - inter.y());
                if (qMin(di1, di2) <= opts.cornerSnapDistM && qMin(dj1, dj2) <= opts.cornerSnapDistM) {
                    if (di1 <= di2) segs[i].p1 = inter;
                    else segs[i].p2 = inter;
                    if (dj1 <= dj2) segs[j].p1 = inter;
                    else segs[j].p2 = inter;
                }
            }
        }
    }
}

void detectPairedWallCenterlines(QList<AiPointCloudSegment2D> &segs,
                                 const AiPointCloudSliceOptions &opts,
                                 QList<AiPointCloudSegment2D> &centerlinesOut)
{
    centerlinesOut.clear();
    if (!opts.detectPairedWalls || segs.size() < 2) return;

    std::vector<bool> matched(static_cast<std::size_t>(segs.size()), false);
    for (int i = 0; i < segs.size(); ++i) {
        if (matched[static_cast<std::size_t>(i)]) continue;
        const double angI = pcAngleDeg180(segs[i].p1, segs[i].p2);
        const double rad = qDegreesToRadians(angI);
        const QPointF dir(std::cos(rad), std::sin(rad));
        const QPointF nrm(-dir.y(), dir.x());
        const QPointF orig = segs[i].p1;
        const double lenI = std::hypot(segs[i].p2.x() - segs[i].p1.x(), segs[i].p2.y() - segs[i].p1.y());
        const double ti0 = 0.0;
        const double ti1 = (segs[i].p2.x() - orig.x()) * dir.x() + (segs[i].p2.y() - orig.y()) * dir.y();
        const double loI = qMin(ti0, ti1), hiI = qMax(ti0, ti1);

        int bestJ = -1;
        double bestSep = 1e9;
        double bestOvlLo = 0.0, bestOvlHi = 0.0, bestSignedSep = 0.0;

        for (int j = i + 1; j < segs.size(); ++j) {
            if (matched[static_cast<std::size_t>(j)]) continue;
            if (pcAngleDiff180(pcAngleDeg180(segs[j].p1, segs[j].p2), angI) > 3.5) continue;
            const double tjA = (segs[j].p1.x() - orig.x()) * dir.x() + (segs[j].p1.y() - orig.y()) * dir.y();
            const double tjB = (segs[j].p2.x() - orig.x()) * dir.x() + (segs[j].p2.y() - orig.y()) * dir.y();
            const double loJ = qMin(tjA, tjB), hiJ = qMax(tjA, tjB);
            const double ovlLo = qMax(loI, loJ);
            const double ovlHi = qMin(hiI, hiJ);
            const double ovl = ovlHi - ovlLo;
            if (ovl < qMin(0.30, 0.6 * lenI)) continue;

            const QPointF midJ = 0.5 * (segs[j].p1 + segs[j].p2);
            const double signedSep = (midJ.x() - orig.x()) * nrm.x() + (midJ.y() - orig.y()) * nrm.y();
            const double sep = std::fabs(signedSep);
            if (sep >= opts.minWallThicknessM && sep <= opts.maxWallThicknessM && sep < bestSep) {
                bestSep = sep;
                bestJ = j;
                bestOvlLo = ovlLo;
                bestOvlHi = ovlHi;
                bestSignedSep = signedSep;
            }
        }

        if (bestJ >= 0) {
            matched[static_cast<std::size_t>(i)] = true;
            matched[static_cast<std::size_t>(bestJ)] = true;
            segs[i].pairedWall = true;
            segs[i].wallThicknessM = bestSep;
            segs[bestJ].pairedWall = true;
            segs[bestJ].wallThicknessM = bestSep;

            AiPointCloudSegment2D cl;
            cl.p1 = orig + dir * bestOvlLo + nrm * (0.5 * bestSignedSep);
            cl.p2 = orig + dir * bestOvlHi + nrm * (0.5 * bestSignedSep);
            cl.inlierCount = segs[i].inlierCount + segs[bestJ].inlierCount;
            cl.rmsErrorM = 0.5 * (segs[i].rmsErrorM + segs[bestJ].rmsErrorM);
            cl.pairedWall = true;
            cl.wallThicknessM = bestSep;
            cl.layer = QStringLiteral("PC_WALL_CONTOURS");
            centerlinesOut.append(cl);
        }
    }
}

// ── Point Cloud DXF AC1021 (UTF-8) Writer ───────────────────────────────────

QByteArray pcDxfNum(double v)
{
    if (std::fabs(v) < 5e-9) v = 0.0;
    return QByteArray::number(v, 'f', 4);
}

QByteArray pcDxfText(const QString &s)
{
    QString clean;
    clean.reserve(s.size());
    for (const QChar ch : s) {
        if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) clean += QLatin1Char(' ');
        else if (ch.unicode() >= 32 && ch.unicode() != 127) clean += ch;
    }
    return clean.toUtf8();
}

int pcLayerAci(const QString &layer)
{
    if (layer == QLatin1String("PC_WALL_CONTOURS")) return 7;
    if (layer == QLatin1String("PC_SECTION_PROFILE")) return 5;
    if (layer == QLatin1String("PC_SLICE_SAMPLES")) return 8;
    if (layer == QLatin1String("PC_ELEVATION_GRID")) return 3;
    return 7;
}

class PointCloudDxfWriter
{
public:
    QByteArray write(const AiPointCloudSliceResult &slice,
                     int maxSamplePoints,
                     bool includeElevationGrid)
    {
        const QStringList layers{
            QStringLiteral("0"),
            QStringLiteral("PC_WALL_CONTOURS"),
            QStringLiteral("PC_SLICE_SAMPLES"),
            QStringLiteral("PC_SECTION_PROFILE"),
            QStringLiteral("PC_ELEVATION_GRID")
        };

        // Coordinates in DXF are in millimetres (metres * 1000.0)
        const QRectF bM = slice.bounds2DM.isValid() ? slice.bounds2DM : QRectF(0.0, 0.0, 1.0, 1.0);
        const QRectF extMm(bM.left() * 1000.0, bM.top() * 1000.0,
                           qMax(100.0, bM.width() * 1000.0), qMax(100.0, bM.height() * 1000.0));

        g(0, "SECTION"); g(2, "HEADER");
        g(9, "$ACADVER"); g(1, "AC1021");
        g(9, "$DWGCODEPAGE"); g(3, "ANSI_1252");
        g(9, "$INSBASE"); pt(10, QPointF(0.0, 0.0));
        g(9, "$EXTMIN"); pt(10, QPointF(extMm.left(), extMm.top()));
        g(9, "$EXTMAX"); pt(10, QPointF(extMm.right(), extMm.bottom()));
        g(9, "$INSUNITS"); g(70, "4");    // Millimetres
        g(9, "$MEASUREMENT"); g(70, "1"); // Metric
        g(9, "$LTSCALE"); g(40, "100.0");
        g(9, "$HANDSEED"); g(5, "FFFFFFF");
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "CLASSES"); g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "TABLES");
        table("VPORT", "8", 1);
        record("VPORT", "8", "AcDbViewportTableRecord", "*Active");
        g(70, "0"); g(10, "0.0"); g(20, "0.0"); g(11, "1.0"); g(21, "1.0");
        g(12, pcDxfNum(extMm.center().x())); g(22, pcDxfNum(extMm.center().y()));
        g(13, "0.0"); g(23, "0.0"); g(14, "10.0"); g(24, "10.0"); g(15, "10.0"); g(25, "10.0");
        g(16, "0.0"); g(26, "0.0"); g(36, "1.0"); g(17, "0.0"); g(27, "0.0"); g(37, "0.0");
        g(40, pcDxfNum(qMax(100.0, extMm.height() * 1.15))); g(41, "1.5"); g(42, "50.0");
        g(43, "0.0"); g(44, "0.0"); g(50, "0.0"); g(51, "0.0");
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
            record("LAYER", "2", "AcDbLayerTableRecord", pcDxfText(l));
            g(70, "0");
            g(62, QByteArray::number(pcLayerAci(l)));
            g(6, l == QLatin1String("PC_ELEVATION_GRID") ? "DASHED" : "Continuous");
            g(370, "-3");
            g(390, "F");
        }
        g(0, "ENDTAB");

        table("STYLE", "3", 1);
        record("STYLE", "3", "AcDbTextStyleTableRecord", "Standard");
        g(70, "0"); g(40, "0.0"); g(41, "1.0"); g(50, "0.0"); g(71, "0"); g(42, "150.0"); g(3, "arial.ttf"); g(4, "");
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

        // 1. Extracted wall / profile segments
        const QString defaultLayer = (slice.mode == AiPointCloudSliceOptions::Mode::HorizontalPlan)
            ? QStringLiteral("PC_WALL_CONTOURS")
            : QStringLiteral("PC_SECTION_PROFILE");
        for (const AiPointCloudSegment2D &s : slice.extractedSegments) {
            const QString lyr = s.layer.isEmpty() ? defaultLayer : s.layer;
            writeLine(s.p1 * 1000.0, s.p2 * 1000.0, lyr, false, 50);
        }

        // 2. Decimated slice sample points on PC_SLICE_SAMPLES
        if (maxSamplePoints > 0 && !slice.slicePoints2D.isEmpty()) {
            const int total = slice.slicePoints2D.size();
            const int stride = qMax(1, total / maxSamplePoints);
            for (int i = 0; i < total; i += stride) {
                writePoint(slice.slicePoints2D.at(i) * 1000.0, QStringLiteral("PC_SLICE_SAMPLES"));
            }
        }

        // 3. Elevation / coordinate reference grid on PC_ELEVATION_GRID
        if (includeElevationGrid) {
            const double textH = qBound(80.0, extMm.height() * 0.032, 300.0);
            if (slice.mode == AiPointCloudSliceOptions::Mode::VerticalProfile) {
                const double x0 = extMm.left() - 300.0;
                const double x1 = extMm.right() + 300.0;
                for (double z : slice.detectedHorizontalPlanesZ) {
                    const double yMm = z * 1000.0;
                    writeLine(QPointF(x0, yMm), QPointF(x1, yMm), QStringLiteral("PC_ELEVATION_GRID"), true, 18);
                    writeText(QPointF(x0, yMm + textH * 0.25),
                              QStringLiteral("Отм. %1%2 м").arg(z >= 0.0 ? QStringLiteral("+") : QString()).arg(z, 0, 'f', 3),
                              textH, QStringLiteral("PC_ELEVATION_GRID"));
                }
            } else {
                const double labelY = extMm.bottom() + textH * 1.2;
                const QString title = QStringLiteral("Срез плана Z=%1 м (сегментов: %2, сдвиг X=%3 Y=%4)")
                                          .arg(slice.sliceHeightM, 0, 'f', 2)
                                          .arg(slice.extractedSegments.size())
                                          .arg(slice.originShiftX, 0, 'f', 1)
                                          .arg(slice.originShiftY, 0, 'f', 1);
                writeText(QPointF(extMm.left(), labelY), title, textH, QStringLiteral("PC_ELEVATION_GRID"));
            }
        }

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
    void g(int code, const QByteArray &v)
    {
        out += QByteArray::number(code).rightJustified(3, ' ') + "\r\n" + v + "\r\n";
    }
    void pt(int code, const QPointF &p)
    {
        g(code, pcDxfNum(p.x()));
        g(code + 10, pcDxfNum(p.y()));
        g(code + 20, "0.0");
    }
    QByteArray handle() { return QByteArray::number(nextHandle++, 16).toUpper(); }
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
    void writeLine(const QPointF &a, const QPointF &b, const QString &layer, bool dashed, int lwCode)
    {
        g(0, "LINE"); g(5, handle()); g(330, "1F"); g(100, "AcDbEntity");
        g(8, pcDxfText(layer));
        if (dashed) g(6, "DASHED");
        g(62, QByteArray::number(pcLayerAci(layer)));
        g(370, QByteArray::number(lwCode));
        g(100, "AcDbLine");
        pt(10, a);
        pt(11, b);
    }
    void writePoint(const QPointF &p, const QString &layer)
    {
        g(0, "POINT"); g(5, handle()); g(330, "1F"); g(100, "AcDbEntity");
        g(8, pcDxfText(layer));
        g(62, QByteArray::number(pcLayerAci(layer)));
        g(100, "AcDbPoint");
        pt(10, p);
    }
    void writeText(const QPointF &p, const QString &text, double heightMm, const QString &layer)
    {
        g(0, "TEXT"); g(5, handle()); g(330, "1F"); g(100, "AcDbEntity");
        g(8, pcDxfText(layer));
        g(62, QByteArray::number(pcLayerAci(layer)));
        g(100, "AcDbText");
        pt(10, p);
        g(40, pcDxfNum(qMax(1.0, heightMm)));
        g(1, pcDxfText(text));
        g(50, "0.0");
        g(7, "Standard");
        g(100, "AcDbText");
    }

    QByteArray out;
    quint32 nextHandle = 0x100;
};

} // namespace

bool AiPointCloudSlicer::extractSlice(const AiPointCloudData &cloud,
                                      const AiPointCloudSliceOptions &options,
                                      AiPointCloudSliceResult &out)
{
    out = AiPointCloudSliceResult{};
    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Построение среза облака точек остановлено пользователем.");
        return false;
    }
    if (!cloud.ok || cloud.points.empty()) {
        out.error = QStringLiteral("Облако точек пустое или не загружено.");
        return false;
    }
    if (!(options.sliceThicknessM > 0.0) || !(options.ransacInlierDistM > 0.0)) {
        out.error = QStringLiteral("Толщина среза и порог RANSAC должны быть больше нуля.");
        return false;
    }

    out.mode = options.mode;
    out.sliceThicknessM = options.sliceThicknessM;
    out.originShiftX = cloud.originShiftX;
    out.originShiftY = cloud.originShiftY;
    out.originShiftZ = cloud.originShiftZ;
    out.detectedHorizontalPlanesZ = cloud.detectedHorizontalPlanesZ;

    // 1. Collect 2D projected slice points
    if (options.mode == AiPointCloudSliceOptions::Mode::HorizontalPlan) {
        double hM = options.sliceHeightM;
        if (!std::isfinite(hM)) {
            if (cloud.hasFloorPlane) {
                hM = cloud.floorZ + 1.2;
                if (cloud.hasCeilingPlane && hM > cloud.ceilingZ - 0.15) {
                    hM = 0.5 * (cloud.floorZ + cloud.ceilingZ);
                } else if (hM > cloud.maxZ - 0.05) {
                    hM = 0.5 * (cloud.minZ + cloud.maxZ);
                }
            } else {
                hM = 0.5 * (cloud.minZ + cloud.maxZ);
            }
        }
        out.sliceHeightM = hM;
        const double halfThick = 0.5 * options.sliceThicknessM;
        for (const auto &p : cloud.points) {
            if (std::fabs(p.z - hM) <= halfThick) {
                out.slicePoints2D.append(QPointF(p.x, p.y));
            }
        }
    } else {
        const double dx = options.profileEnd.x() - options.profileStart.x();
        const double dy = options.profileEnd.y() - options.profileStart.y();
        const double axisLen = std::hypot(dx, dy);
        if (axisLen < 1e-4) {
            out.error = QStringLiteral("Ось вертикального профиля имеет нулевую длину.");
            return false;
        }
        const QPointF dir(dx / axisLen, dy / axisLen);
        const QPointF nrm(-dir.y(), dir.x());
        const double halfW = qMax(0.02, options.profileCorridorHalfWidthM);
        out.sliceHeightM = 0.0;
        for (const auto &p : cloud.points) {
            const double rx = p.x - options.profileStart.x();
            const double ry = p.y - options.profileStart.y();
            const double perp = std::fabs(rx * nrm.x() + ry * nrm.y());
            if (perp > halfW) continue;
            const double along = rx * dir.x() + ry * dir.y();
            if (along < -0.25 || along > axisLen + 0.25) continue;
            out.slicePoints2D.append(QPointF(along, p.z));
        }
    }

    if (out.slicePoints2D.size() < 4) {
        out.error = QStringLiteral("В заданном срезе слишком мало точек (%1).").arg(out.slicePoints2D.size());
        return false;
    }

    // Compute 2D bounds
    double minU = std::numeric_limits<double>::infinity();
    double minV = std::numeric_limits<double>::infinity();
    double maxU = -std::numeric_limits<double>::infinity();
    double maxV = -std::numeric_limits<double>::infinity();
    for (const QPointF &p : std::as_const(out.slicePoints2D)) {
        minU = qMin(minU, p.x()); maxU = qMax(maxU, p.x());
        minV = qMin(minV, p.y()); maxV = qMax(maxV, p.y());
    }
    out.bounds2DM = QRectF(minU, minV, maxU - minU, maxV - minV);

    // 2. Deduplicate 2D slice points on a 1.5 cm grid for uniform, fast RANSAC line extraction
    QList<QPointF> ransacPts;
    {
        constexpr double kCell = 0.015;
        constexpr double kInvCell = 1.0 / kCell;
        struct Acc2 { double sx = 0.0; double sy = 0.0; int n = 0; };
        std::unordered_map<std::uint64_t, Acc2> grid2;
        grid2.reserve(static_cast<std::size_t>(out.slicePoints2D.size()));
        for (const QPointF &p : std::as_const(out.slicePoints2D)) {
            const std::uint32_t ix = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(p.x() * kInvCell)));
            const std::uint32_t iy = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(p.y() * kInvCell)));
            const std::uint64_t k = (static_cast<std::uint64_t>(ix) << 32) | static_cast<std::uint64_t>(iy);
            Acc2 &a = grid2[k];
            a.sx += p.x();
            a.sy += p.y();
            ++a.n;
        }
        ransacPts.reserve(static_cast<qsizetype>(grid2.size()));
        for (const auto &kv : grid2) {
            const double inv = 1.0 / static_cast<double>(kv.second.n);
            ransacPts.append(QPointF(kv.second.sx * inv, kv.second.sy * inv));
        }
        // Sort deterministically so iterative RANSAC is 100% reproducible across platforms/unordered_map seeds
        std::sort(ransacPts.begin(), ransacPts.end(), [](const QPointF &a, const QPointF &b) {
            if (a.x() != b.x()) return a.x() < b.x();
            return a.y() < b.y();
        });
    }

    // 3. Iterative 2D RANSAC line extraction with doorway-preserving gap splitting
    std::vector<int> active;
    active.reserve(static_cast<std::size_t>(ransacPts.size()));
    for (int i = 0; i < ransacPts.size(); ++i) active.push_back(i);

    std::mt19937_64 rng(0x5A1C3E2DULL);
    const int minInliers = qMax(4, options.ransacMinInliers);
    const double distTol = options.ransacInlierDistM;
    const QString segLayer = (options.mode == AiPointCloudSliceOptions::Mode::HorizontalPlan)
        ? QStringLiteral("PC_WALL_CONTOURS")
        : QStringLiteral("PC_SECTION_PROFILE");

    int emptyRounds = 0;
    while (static_cast<int>(active.size()) >= minInliers &&
           out.extractedSegments.size() < options.ransacMaxSegments &&
           emptyRounds < 6) {
        if (AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Построение среза облака точек остановлено пользователем.");
            return false;
        }

        const int actN = static_cast<int>(active.size());
        std::uniform_int_distribution<int> pick(0, actN - 1);

        int bestCount = 0;
        double bestA = 0.0, bestB = 0.0, bestC = 0.0;

        for (int iter = 0; iter < options.ransacIterations; ++iter) {
            const int i1 = active[static_cast<std::size_t>(pick(rng))];
            const int i2 = active[static_cast<std::size_t>(pick(rng))];
            if (i1 == i2) continue;
            const QPointF &p1 = ransacPts.at(i1);
            const QPointF &p2 = ransacPts.at(i2);
            const double dx = p2.x() - p1.x();
            const double dy = p2.y() - p1.y();
            const double d = std::hypot(dx, dy);
            if (d < 0.08 || d > 80.0) continue;

            const double a = -dy / d;
            const double b = dx / d;
            const double c = -(a * p1.x() + b * p1.y());

            int cnt = 0;
            for (int idx : active) {
                const QPointF &q = ransacPts.at(idx);
                if (std::fabs(a * q.x() + b * q.y() + c) <= distTol) {
                    ++cnt;
                }
            }
            if (cnt > bestCount) {
                bestCount = cnt;
                bestA = a;
                bestB = b;
                bestC = c;
            }
        }

        if (bestCount < minInliers) {
            break;
        }

        // Gather inliers and refine with exact PCA total least squares
        std::vector<int> inliers;
        inliers.reserve(static_cast<std::size_t>(bestCount));
        for (int idx : active) {
            const QPointF &q = ransacPts.at(idx);
            if (std::fabs(bestA * q.x() + bestB * q.y() + bestC) <= distTol) {
                inliers.push_back(idx);
            }
        }
        QPointF centroid, dir;
        double rms = 0.0;
        if (!fitLine2DPca(ransacPts, inliers, centroid, dir, rms)) {
            break;
        }
        const QPointF nrm(-dir.y(), dir.x());

        // Re-collect inliers around the PCA-refined line and project onto parameter t
        struct ProjPt { int idx; double t; };
        std::vector<ProjPt> proj;
        proj.reserve(inliers.size() + 32);
        const double refTol = distTol * 1.15;
        for (int idx : active) {
            const QPointF &q = ransacPts.at(idx);
            const double perp = std::fabs((q.x() - centroid.x()) * nrm.x() + (q.y() - centroid.y()) * nrm.y());
            if (perp <= refTol) {
                const double t = (q.x() - centroid.x()) * dir.x() + (q.y() - centroid.y()) * dir.y();
                proj.push_back(ProjPt{idx, t});
            }
        }
        if (static_cast<int>(proj.size()) < minInliers) {
            ++emptyRounds;
            continue;
        }
        std::sort(proj.begin(), proj.end(), [](const ProjPt &a, const ProjPt &b) { return a.t < b.t; });

        // Split along t at gaps > maxContiguousGapM (preserves 0.9 m doorways cleanly!)
        std::unordered_set<int> consumed;
        bool acceptedAny = false;
        std::size_t r0 = 0;
        while (r0 < proj.size()) {
            std::size_t r1 = r0;
            while (r1 + 1 < proj.size() && (proj[r1 + 1].t - proj[r1].t) <= options.maxContiguousGapM) {
                ++r1;
            }
            const int runCnt = static_cast<int>(r1 - r0 + 1);
            const double runLen = proj[r1].t - proj[r0].t;
            if (runCnt >= minInliers && runLen >= options.minSegmentLengthM) {
                // Refit PCA strictly on this contiguous run for maximum endpoint & angle accuracy
                std::vector<int> runIdx;
                runIdx.reserve(static_cast<std::size_t>(runCnt));
                for (std::size_t k = r0; k <= r1; ++k) {
                    runIdx.push_back(proj[k].idx);
                    consumed.insert(proj[k].idx);
                }
                QPointF rc, rd;
                double rRms = 0.0;
                if (fitLine2DPca(ransacPts, runIdx, rc, rd, rRms)) {
                    double tMin = std::numeric_limits<double>::infinity();
                    double tMax = -std::numeric_limits<double>::infinity();
                    for (int idx : runIdx) {
                        const double t = (ransacPts.at(idx).x() - rc.x()) * rd.x()
                                       + (ransacPts.at(idx).y() - rc.y()) * rd.y();
                        tMin = qMin(tMin, t);
                        tMax = qMax(tMax, t);
                    }
                    AiPointCloudSegment2D seg;
                    seg.p1 = rc + rd * tMin;
                    seg.p2 = rc + rd * tMax;
                    seg.inlierCount = runCnt;
                    seg.rmsErrorM = rRms;
                    seg.layer = segLayer;
                    out.extractedSegments.append(seg);
                    acceptedAny = true;
                }
            }
            r0 = r1 + 1;
        }

        if (!acceptedAny) {
            // Consume the tested inliers so RANSAC doesn't stall on short noisy blobs
            for (const ProjPt &pp : proj) consumed.insert(pp.idx);
            ++emptyRounds;
        } else {
            emptyRounds = 0;
        }

        std::vector<int> nextActive;
        nextActive.reserve(active.size());
        for (int idx : active) {
            if (consumed.find(idx) == consumed.end()) nextActive.push_back(idx);
        }
        active.swap(nextActive);
    }

    // 4. Orthogonal regularization, collinear stitching, corner snapping, and double-sided wall pairing
    if (options.mode == AiPointCloudSliceOptions::Mode::HorizontalPlan) {
        out.dominantAxisDeg = dominantAxisDeg(out.extractedSegments);
    }
    regularizeAndStitchSliceSegments(out.extractedSegments, options, out.dominantAxisDeg);
    if (out.extractedSegments.size() >= options.ransacMaxSegments) {
        out.limitations << QStringLiteral("Достигнут предел %1 линий на срез: часть контуров могла не попасть в чертёж.")
                               .arg(options.ransacMaxSegments);
    }
    if (options.mode == AiPointCloudSliceOptions::Mode::HorizontalPlan) {
        detectPairedWallCenterlines(out.extractedSegments, options, out.wallCenterlines);
    }

    out.ok = true;
    return true;
}

bool AiPointCloudSlicer::writeSliceDxf(const AiPointCloudSliceResult &slice,
                                       const QString &dxfPath,
                                       bool allowOverwrite,
                                       int maxSamplePoints,
                                       bool includeElevationGrid,
                                       QString *errOut)
{
    auto fail = [&](const QString &msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    if (!slice.ok || (slice.extractedSegments.isEmpty() && slice.slicePoints2D.isEmpty())) {
        return fail(QStringLiteral("Срез облака точек не содержит данных для записи в DXF."));
    }
    if (dxfPath.trimmed().isEmpty()) {
        return fail(QStringLiteral("Не указан путь выходного DXF-файла."));
    }
    if (!allowOverwrite && QFileInfo::exists(dxfPath)) {
        return fail(QStringLiteral("Файл DXF уже существует: %1").arg(dxfPath));
    }
    const QString dir = QFileInfo(dxfPath).absolutePath();
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("Не удалось создать каталог для DXF: %1").arg(dir));
    }

    const QString staged = dir + QStringLiteral("/.aipc_%1.dxf").arg(QUuid::createUuid().toString(QUuid::Id128).left(10));
    AiOwnedTempFile guard(staged);
    const QByteArray bytes = PointCloudDxfWriter().write(slice, maxSamplePoints, includeElevationGrid);
    QFile f(staged);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.flush()) {
        f.close();
        return fail(QStringLiteral("Не удалось записать DXF облака точек: %1").arg(dxfPath));
    }
    f.close();

    QString repErr;
    if (!AiFileBoundaryPolicy::atomicReplaceFile(staged, dxfPath, allowOverwrite, &repErr)) {
        return fail(repErr);
    }
    guard.release();
    return true;
}

bool AiPointCloudSlicer::renderSlicePreviewPng(const AiPointCloudSliceResult &slice,
                                               const QString &pngPath,
                                               int widthPx,
                                               int heightPx,
                                               bool allowOverwrite,
                                               QString *errOut)
{
    auto fail = [&](const QString &msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    if (!slice.ok || slice.slicePoints2D.isEmpty()) {
        return fail(QStringLiteral("Нет точек среза для рендера карты плотности PNG."));
    }
    if (pngPath.trimmed().isEmpty()) {
        return fail(QStringLiteral("Не указан путь выходного PNG-файла."));
    }
    if (!allowOverwrite && QFileInfo::exists(pngPath)) {
        return fail(QStringLiteral("Файл PNG уже существует: %1").arg(pngPath));
    }

    const int W = qBound(320, widthPx, 4096);
    const int H = qBound(240, heightPx, 4096);
    const int padLeft = 64, padRight = 36, padTop = 58, padBottom = 60;
    const int plotW = qMax(64, W - padLeft - padRight);
    const int plotH = qMax(64, H - padTop - padBottom);

    QRectF b = slice.bounds2DM;
    if (!b.isValid() || b.width() < 1e-4) b = QRectF(b.left() - 0.5, b.top() - 0.5, 1.0, 1.0);
    const double margin = qMax(0.25, 0.08 * qMax(b.width(), b.height()));
    const double minU = b.left() - margin;
    const double maxU = b.right() + margin;
    const double minV = b.top() - margin;
    const double maxV = b.bottom() + margin;

    const double scale = qMin(static_cast<double>(plotW) / qMax(1e-6, maxU - minU),
                              static_cast<double>(plotH) / qMax(1e-6, maxV - minV));
    const double drawW = (maxU - minU) * scale;
    const double drawH = (maxV - minV) * scale;
    const double offX = padLeft + 0.5 * (plotW - drawW);
    const double offY = padTop + 0.5 * (plotH - drawH);

    auto worldToPx = [&](const QPointF &wPt) -> QPointF {
        const double px = offX + (wPt.x() - minU) * scale;
        const double py = offY + (maxV - wPt.y()) * scale; // Y up -> screen Y down
        return QPointF(px, py);
    };

    // Build 2D density accumulation buffer (4x4 px bins for smooth visibility)
    constexpr int kBin = 4;
    const int gW = qMax(1, (W + kBin - 1) / kBin);
    const int gH = qMax(1, (H + kBin - 1) / kBin);
    std::vector<int> density(static_cast<std::size_t>(gW) * static_cast<std::size_t>(gH), 0);
    int maxDensity = 1;
    for (const QPointF &pt : std::as_const(slice.slicePoints2D)) {
        const QPointF sp = worldToPx(pt);
        const int gx = static_cast<int>(sp.x()) / kBin;
        const int gy = static_cast<int>(sp.y()) / kBin;
        if (gx >= 0 && gx < gW && gy >= 0 && gy < gH) {
            const int v = ++density[static_cast<std::size_t>(gy) * static_cast<std::size_t>(gW) + static_cast<std::size_t>(gx)];
            if (v > maxDensity) maxDensity = v;
        }
    }

    QImage img(W, H, QImage::Format_RGB32);
    img.fill(QColor(15, 23, 42)); // Deep engineering slate background

    // Fonts exist only in a GUI application; a console host gets the picture without captions.
    const bool canDrawText = qobject_cast<QGuiApplication *>(QCoreApplication::instance()) != nullptr;
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);

    // 1. Metric background grid
    const double span = qMax(maxU - minU, maxV - minV);
    double gridStep = 1.0;
    if (span > 40.0) gridStep = 5.0;
    else if (span > 16.0) gridStep = 2.0;
    else if (span < 3.0) gridStep = 0.5;

    p.setPen(QPen(QColor(30, 41, 59), 1.0));
    const double uStart = std::ceil(minU / gridStep) * gridStep;
    for (double u = uStart; u <= maxU + 1e-6; u += gridStep) {
        const double px = worldToPx(QPointF(u, minV)).x();
        p.drawLine(QPointF(px, padTop), QPointF(px, H - padBottom));
    }
    const double vStart = std::ceil(minV / gridStep) * gridStep;
    for (double v = vStart; v <= maxV + 1e-6; v += gridStep) {
        const double py = worldToPx(QPointF(minU, v)).y();
        p.drawLine(QPointF(padLeft, py), QPointF(W - padRight, py));
    }

    // 2. Point-cloud density heatmap (log-normalized cyan -> teal -> amber)
    const double logMax = std::log1p(static_cast<double>(maxDensity));
    for (int gy = 0; gy < gH; ++gy) {
        for (int gx = 0; gx < gW; ++gx) {
            const int c = density[static_cast<std::size_t>(gy) * static_cast<std::size_t>(gW) + static_cast<std::size_t>(gx)];
            if (c <= 0) continue;
            const double norm = qBound(0.0, std::log1p(static_cast<double>(c)) / qMax(1e-6, logMax), 1.0);
            QColor col;
            if (norm < 0.5) {
                const double t = norm * 2.0;
                col = QColor(static_cast<int>(14 + 42 * t),
                             static_cast<int>(116 + 73 * t),
                             static_cast<int>(144 + 104 * t));
            } else {
                const double t = (norm - 0.5) * 2.0;
                col = QColor(static_cast<int>(56 + 194 * t),
                             static_cast<int>(189 + 15 * t),
                             static_cast<int>(248 - 227 * t));
            }
            p.fillRect(gx * kBin, gy * kBin, kBin, kBin, col);
        }
    }

    // 3. Elevation reference lines in vertical profile mode
    if (slice.mode == AiPointCloudSliceOptions::Mode::VerticalProfile) {
        QPen elevPen(QColor(74, 222, 128), 1.5, Qt::DashLine);
        p.setPen(elevPen);
        for (double z : slice.detectedHorizontalPlanesZ) {
            const double py = worldToPx(QPointF(minU, z)).y();
            p.drawLine(QPointF(padLeft, py), QPointF(W - padRight, py));
            if (canDrawText) p.drawText(QPointF(padLeft + 6, py - 5),
                       QStringLiteral("Z=%1%2 м").arg(z >= 0.0 ? QStringLiteral("+") : QString()).arg(z, 0, 'f', 2));
        }
    }

    // 4. Extracted RANSAC wall / profile segments overlaid in vivid orange-red
    QPen wallPen(QColor(249, 115, 22), 3.0, Qt::SolidLine, Qt::RoundCap);
    p.setPen(wallPen);
    for (const AiPointCloudSegment2D &seg : slice.extractedSegments) {
        const QPointF a = worldToPx(seg.p1);
        const QPointF bb = worldToPx(seg.p2);
        p.drawLine(a, bb);
        p.setBrush(QColor(254, 215, 170));
        p.drawEllipse(a, 3.0, 3.0);
        p.drawEllipse(bb, 3.0, 3.0);
    }

    // Paired wall centerlines in emerald dashed
    if (!slice.wallCenterlines.isEmpty()) {
        p.setPen(QPen(QColor(52, 211, 153), 1.8, Qt::DashDotLine));
        for (const AiPointCloudSegment2D &cl : slice.wallCenterlines) {
            p.drawLine(worldToPx(cl.p1), worldToPx(cl.p2));
        }
    }

    // 5. Header bar & metric scale bar
    p.fillRect(0, 0, W, padTop - 8, QColor(15, 23, 42, 235));
    if (canDrawText) {
        QFont titleFont(QStringLiteral("DejaVu Sans"));
        titleFont.setPixelSize(16);
        titleFont.setBold(true);
        p.setFont(titleFont);
    }
    p.setPen(QColor(241, 245, 249));
    const QString header = (slice.mode == AiPointCloudSliceOptions::Mode::HorizontalPlan)
        ? QStringLiteral("Облако точек: срез плана Z=%1 м (±%2 м) · точек: %3 · контуров стен: %4")
              .arg(slice.sliceHeightM, 0, 'f', 2)
              .arg(slice.sliceThicknessM * 0.5, 0, 'f', 2)
              .arg(slice.slicePoints2D.size())
              .arg(slice.extractedSegments.size())
        : QStringLiteral("Облако точек: вертикальный профиль · точек: %1 · сегментов: %2")
              .arg(slice.slicePoints2D.size())
              .arg(slice.extractedSegments.size());
    if (canDrawText) p.drawText(QRectF(16, 8, W - 32, 32), Qt::AlignVCenter | Qt::AlignLeft, header);

    // Metric scale bar at bottom-right
    double barMeters = 1.0;
    const double targetBarPx = 140.0;
    const double rawBarM = targetBarPx / qMax(1e-6, scale);
    if (rawBarM >= 5.0) barMeters = 5.0;
    else if (rawBarM >= 2.0) barMeters = 2.0;
    else if (rawBarM >= 1.0) barMeters = 1.0;
    else if (rawBarM >= 0.5) barMeters = 0.5;
    else barMeters = 0.2;

    const double barPx = barMeters * scale;
    const double bx1 = W - padRight - 10.0;
    const double bx0 = bx1 - barPx;
    const double by = H - 24.0;
    p.setPen(QPen(QColor(241, 245, 249), 2.5));
    p.drawLine(QPointF(bx0, by), QPointF(bx1, by));
    p.drawLine(QPointF(bx0, by - 6), QPointF(bx0, by + 6));
    p.drawLine(QPointF(bx1, by - 6), QPointF(bx1, by + 6));
    if (canDrawText) {
        QFont barFont(QStringLiteral("DejaVu Sans"));
        barFont.setPixelSize(13);
        p.setFont(barFont);
        p.drawText(QRectF(bx0, by - 26, barPx, 20), Qt::AlignCenter,
                   QStringLiteral("%1 м").arg(barMeters, 0, 'f', barMeters < 1.0 ? 1 : 0));
    }

    p.end();

    const QString dir = QFileInfo(pngPath).absolutePath();
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("Не удалось создать каталог для PNG: %1").arg(dir));
    }
    const QString staged = dir + QStringLiteral("/.aipc_%1.png").arg(QUuid::createUuid().toString(QUuid::Id128).left(10));
    AiOwnedTempFile guard(staged);
    if (!img.save(staged, "PNG")) {
        return fail(QStringLiteral("Не удалось сохранить карту плотности PNG: %1").arg(pngPath));
    }
    QString repErr;
    if (!AiFileBoundaryPolicy::atomicReplaceFile(staged, pngPath, allowOverwrite, &repErr)) {
        return fail(repErr);
    }
    guard.release();
    return true;
}
