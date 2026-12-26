#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QPen>
#include <QTemporaryDir>
#include <QtMath>
#include <QtTest/QtTest>
#include <atomic>
#include <cstring>
#include <random>
#include <vector>

#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiToolCancellation.h"
#include "documents/AiPdfVectorExtractor.h"
#include "documents/AiRasterToCadVectorizer.h"
#include "engineering/AiPointCloudSlicer.h"

namespace {

QJsonObject inspectDxf(const QString &dxfPath)
{
    const QJsonObject res = AiDwgEngine::inspectDwg(QJsonObject{
        {QStringLiteral("file_path"), dxfPath},
        {QStringLiteral("include_quantities"), true}
    });
    return res.value(QStringLiteral("ok")).toBool() ? res.value(QStringLiteral("result")).toObject() : res;
}

int extractEntityTypeCount(const QString &dxfPath, const char *typeName)
{
    const QJsonObject res = AiDwgEngine::extractDwgData(QJsonObject{
        {QStringLiteral("file_path"), dxfPath},
        {QStringLiteral("entity_types"), QJsonArray{QLatin1String(typeName)}},
        {QStringLiteral("max_rows"), 500}
    });
    if (!res.value(QStringLiteral("ok")).toBool()) return -1;
    return res.value(QStringLiteral("result")).toObject().value(QStringLiteral("row_count")).toInt();
}

int layerEntityCount(const QJsonObject &inspection, const char *layerName)
{
    for (const QJsonValue &v : inspection.value(QStringLiteral("layers")).toArray()) {
        const QJsonObject obj = v.toObject();
        if (obj.value(QStringLiteral("name")).toString() == QLatin1String(layerName)) {
            return obj.value(QStringLiteral("entity_count")).toInt();
        }
    }
    return -1;
}

double layerTotalLength(const QJsonObject &inspection, const char *layerName)
{
    for (const QJsonValue &v : inspection.value(QStringLiteral("layers")).toArray()) {
        const QJsonObject obj = v.toObject();
        if (obj.value(QStringLiteral("name")).toString() == QLatin1String(layerName)) {
            return obj.value(QStringLiteral("total_length")).toDouble();
        }
    }
    return -1.0;
}

bool hasLayerName(const QJsonObject &inspection, const char *layerName)
{
    return layerEntityCount(inspection, layerName) >= 0;
}

void writeRasterScanPdf(const QString &pdfPath, const QImage &scanImage, const QSizeF &sheetMm)
{
    QPdfWriter writer(pdfPath);
    writer.setResolution(300);
    const bool land = sheetMm.width() > sheetMm.height();
    const QSizeF portrait = land ? sheetMm.transposed() : sheetMm;
    writer.setPageLayout(QPageLayout(
        QPageSize(portrait, QPageSize::Millimeter, QString(), QPageSize::ExactMatch),
        land ? QPageLayout::Landscape : QPageLayout::Portrait,
        QMarginsF(0, 0, 0, 0)));
    QPainter p(&writer);
    p.drawImage(QRectF(0, 0, writer.width(), writer.height()), scanImage);
    p.end();
}

struct SynthPt3D
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    std::uint8_t cls = 0;
    std::uint8_t r = 120;
    std::uint8_t g = 140;
    std::uint8_t b = 160;
};

/// Generates a synthetic 6.0 x 4.2 x 3.0 m room with a 0.9 m doorway on the south wall (y=0, x in [2.5, 3.4]),
/// an interior square column (0.4 x 0.4 m centered at (3.0, 2.2)), floor at Z=0.0, ceiling at Z=3.0,
/// optional geodetic offset, and ~5% random floating outlier noise points.
std::vector<SynthPt3D> generateSyntheticRoomCloud(double offsetX, double offsetY, double offsetZ, bool addOutliers)
{
    std::vector<SynthPt3D> pts;
    pts.reserve(25000);
    std::mt19937 rng(20260502u);
    std::normal_distribution<double> jitter(0.0, 0.004);

    // Floor (Z = 0.0) and Ceiling (Z = 3.0), step 0.15 m
    for (double x = 0.0; x <= 6.001; x += 0.15) {
        for (double y = 0.0; y <= 4.201; y += 0.15) {
            pts.push_back(SynthPt3D{offsetX + x, offsetY + y, offsetZ + 0.0 + jitter(rng), 2, 180, 180, 175});
            pts.push_back(SynthPt3D{offsetX + x, offsetY + y, offsetZ + 3.0 + jitter(rng), 6, 220, 220, 225});
        }
    }

    // Perimeter walls: Z from 0.1 to 2.9 (step 0.12 m), horizontal step 0.06 m
    for (double z = 0.10; z <= 2.91; z += 0.12) {
        // South wall y = 0.0 with 0.9 m doorway at x in [2.5, 3.4], height 2.1 m
        for (double x = 0.0; x <= 6.001; x += 0.06) {
            if (x > 2.5 && x < 3.4 && z < 2.1) continue;
            pts.push_back(SynthPt3D{offsetX + x, offsetY + 0.0 + jitter(rng), offsetZ + z, 6, 200, 195, 190});
        }
        // North wall y = 4.2
        for (double x = 0.0; x <= 6.001; x += 0.06) {
            pts.push_back(SynthPt3D{offsetX + x, offsetY + 4.2 + jitter(rng), offsetZ + z, 6, 200, 195, 190});
        }
        // West wall x = 0.0
        for (double y = 0.0; y <= 4.201; y += 0.06) {
            pts.push_back(SynthPt3D{offsetX + 0.0 + jitter(rng), offsetY + y, offsetZ + z, 6, 200, 195, 190});
        }
        // East wall x = 6.0
        for (double y = 0.0; y <= 4.201; y += 0.06) {
            pts.push_back(SynthPt3D{offsetX + 6.0 + jitter(rng), offsetY + y, offsetZ + z, 6, 200, 195, 190});
        }
        // Interior column 0.4 x 0.4 m: x in [2.8, 3.2], y in [2.0, 2.4]
        for (double s = 0.0; s <= 0.401; s += 0.04) {
            pts.push_back(SynthPt3D{offsetX + 2.8 + s, offsetY + 2.0 + jitter(rng), offsetZ + z, 6, 150, 150, 160});
            pts.push_back(SynthPt3D{offsetX + 2.8 + s, offsetY + 2.4 + jitter(rng), offsetZ + z, 6, 150, 150, 160});
            pts.push_back(SynthPt3D{offsetX + 2.8 + jitter(rng), offsetY + 2.0 + s, offsetZ + z, 6, 150, 150, 160});
            pts.push_back(SynthPt3D{offsetX + 3.2 + jitter(rng), offsetY + 2.0 + s, offsetZ + z, 6, 150, 150, 160});
        }
    }

    if (addOutliers) {
        const std::size_t nOutliers = pts.size() / 20; // 5% isolated noise points
        std::uniform_real_distribution<double> ux(-3.0, 9.0);
        std::uniform_real_distribution<double> uy(-3.0, 7.5);
        std::uniform_real_distribution<double> uz(-1.5, 4.5);
        for (std::size_t i = 0; i < nOutliers; ++i) {
            double rx = ux(rng), ry = uy(rng), rz = uz(rng);
            // Keep outliers well away from walls/floor/ceiling so they are true isolated noise
            if (rx > -0.3 && rx < 6.3 && ry > -0.3 && ry < 4.5 && rz > -0.3 && rz < 3.3) {
                rz = (i % 2 == 0) ? (3.6 + (i % 9) * 0.12) : (-0.6 - (i % 9) * 0.12);
            }
            pts.push_back(SynthPt3D{offsetX + rx, offsetY + ry, offsetZ + rz, 7, 255, 0, 0});
        }
    }
    return pts;
}

template <typename T>
void writeLe(QByteArray &buf, int offset, T value)
{
    std::memcpy(buf.data() + offset, &value, sizeof(T));
}

bool writeSyntheticLas(const QString &path,
                       const std::vector<SynthPt3D> &pts,
                       int versionMinor,
                       int pdrf)
{
    const std::uint16_t headerSize = (versionMinor >= 4) ? 375 : ((versionMinor == 3) ? 235 : 227);
    const std::uint32_t offsetToPoints = headerSize;
    std::uint16_t recLen = 20;
    int classOff = 15;
    int rgbOff = -1;
    switch (pdrf) {
    case 0: recLen = 20; classOff = 15; rgbOff = -1; break;
    case 1: recLen = 28; classOff = 15; rgbOff = -1; break;
    case 2: recLen = 26; classOff = 15; rgbOff = 20; break;
    case 3: recLen = 34; classOff = 15; rgbOff = 28; break;
    case 6: recLen = 30; classOff = 16; rgbOff = -1; break;
    case 7: recLen = 36; classOff = 16; rgbOff = 30; break;
    case 8: recLen = 38; classOff = 16; rgbOff = 30; break;
    default: return false;
    }

    double minX = 1e18, maxX = -1e18, minY = 1e18, maxY = -1e18, minZ = 1e18, maxZ = -1e18;
    for (const auto &p : pts) {
        minX = qMin(minX, p.x); maxX = qMax(maxX, p.x);
        minY = qMin(minY, p.y); maxY = qMax(maxY, p.y);
        minZ = qMin(minZ, p.z); maxZ = qMax(maxZ, p.z);
    }
    const double scale = 0.0001; // 0.1 mm resolution
    const double offX = std::floor(minX);
    const double offY = std::floor(minY);
    const double offZ = std::floor(minZ);

    QByteArray hdr(headerSize, '\0');
    std::memcpy(hdr.data(), "LASF", 4);
    hdr[24] = static_cast<char>(1);
    hdr[25] = static_cast<char>(versionMinor);
    writeLe<std::uint16_t>(hdr, 94, headerSize);
    writeLe<std::uint32_t>(hdr, 96, offsetToPoints);
    writeLe<std::uint32_t>(hdr, 100, 0u);
    hdr[104] = static_cast<char>(pdrf);
    writeLe<std::uint16_t>(hdr, 105, recLen);
    writeLe<std::uint32_t>(hdr, 107, (versionMinor < 4) ? static_cast<std::uint32_t>(pts.size()) : 0u);
    writeLe<double>(hdr, 131, scale);
    writeLe<double>(hdr, 139, scale);
    writeLe<double>(hdr, 147, scale);
    writeLe<double>(hdr, 155, offX);
    writeLe<double>(hdr, 163, offY);
    writeLe<double>(hdr, 171, offZ);
    writeLe<double>(hdr, 179, maxX);
    writeLe<double>(hdr, 187, minX);
    writeLe<double>(hdr, 195, maxY);
    writeLe<double>(hdr, 203, minY);
    writeLe<double>(hdr, 211, maxZ);
    writeLe<double>(hdr, 219, minZ);
    if (versionMinor >= 4) {
        writeLe<std::uint64_t>(hdr, 247, static_cast<std::uint64_t>(pts.size()));
    }

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (f.write(hdr) != hdr.size()) return false;

    QByteArray rec(recLen, '\0');
    for (const auto &p : pts) {
        rec.fill('\0');
        const auto ix = static_cast<std::int32_t>(std::llround((p.x - offX) / scale));
        const auto iy = static_cast<std::int32_t>(std::llround((p.y - offY) / scale));
        const auto iz = static_cast<std::int32_t>(std::llround((p.z - offZ) / scale));
        writeLe<std::int32_t>(rec, 0, ix);
        writeLe<std::int32_t>(rec, 4, iy);
        writeLe<std::int32_t>(rec, 8, iz);
        rec[classOff] = static_cast<char>(p.cls);
        if (rgbOff >= 0) {
            writeLe<std::uint16_t>(rec, rgbOff, static_cast<std::uint16_t>(p.r) << 8);
            writeLe<std::uint16_t>(rec, rgbOff + 2, static_cast<std::uint16_t>(p.g) << 8);
            writeLe<std::uint16_t>(rec, rgbOff + 4, static_cast<std::uint16_t>(p.b) << 8);
        }
        if (f.write(rec) != rec.size()) return false;
    }
    return true;
}

} // namespace

class tst_AiScanAndPointCloud : public QObject
{
    Q_OBJECT

private slots:
    void testW5201SauvolaUnevenLightingSpecklesDeskewOcrMaskAndSkeleton();
    void testW5201InvalidInputOomGuardAndCancellation();
    void testW5202VectorizeSkewedFlangeWallsDashedArcsAndDwgCoreRoundtrip();
    void testW5202ReferenceSpanCalibrationAndOverwriteGuard();
    void testW5203PdfRasterScanFallbackAndInspectPdfBooklet();
    void testW5204Las12And14GeodeticVoxelOutlierAndPlaneDetection();
    void testW5204PlyAsciiBinaryXyzPtsErrorsAndCancellation();
    void testW5205FloorplanSliceRansacDoorwayDxfAndVisionPng();
    void testW5205VerticalProfileSliceDxfAndVisionPng();
    void testW5206DoubleSidedWallPairingLas12AndPlyXyzEndToEnd();
    void testW5CrossStreamAgentServiceRasterAndPointCloudTools();
};

void tst_AiScanAndPointCloud::testW5201SauvolaUnevenLightingSpecklesDeskewOcrMaskAndSkeleton()
{
    const int w = 640;
    const int h = 480;
    QImage base(w, h, QImage::Format_Grayscale8);
    for (int y = 0; y < h; ++y) {
        uchar *row = base.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const double gx = static_cast<double>(x) / w;
            const double gy = static_cast<double>(y) / h;
            row[x] = static_cast<uchar>(qBound(135, qRound(248.0 - 55.0 * gx - 48.0 * gy), 255));
        }
    }

    {
        QPainter p(&base);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.translate(w * 0.5, h * 0.5);
        p.rotate(2.3);
        p.translate(-w * 0.5, -h * 0.5);

        p.setPen(QPen(QColor(20, 20, 20), 6.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(100, 90, 440, 300));

        p.setPen(QPen(QColor(25, 25, 25), 2.0));
        p.drawLine(QPointF(100, 240), QPointF(540, 240));

        p.setPen(QPen(QColor(20, 20, 20), 2.0));
        for (int gx = 170; gx <= 260; gx += 15) {
            p.drawLine(QPointF(gx, 125), QPointF(gx, 152));
            p.drawLine(QPointF(gx, 125), QPointF(gx + 8, 138));
        }
    }

    for (int i = 0; i < 18; ++i) {
        const int sx = 20 + (i * 31) % 60;
        const int sy = 20 + (i * 23) % 60;
        base.setPixelColor(sx, sy, QColor(10, 10, 10));
        if (i % 2 == 0) base.setPixelColor(sx + 1, sy, QColor(10, 10, 10));
    }

    AiRasterVectorizeOptions opts;
    opts.sauvolaWindow = 31;
    opts.sauvolaK = 0.25;
    opts.enableSpeckleRemoval = true;
    opts.maxSpeckleAreaPx = 4;
    opts.enableDeskew = true;
    opts.maxDeskewDeg = 7.0;
    opts.deskewPrecisionDeg = 0.05;
    opts.enableOcr = true;
    opts.customOcrCallback = [](const QImage &deskewed,
                                QList<AiOcrTextBox> &boxesOut,
                                QString &langOut,
                                QString &errOut) -> bool {
        Q_UNUSED(errOut)
        langOut = QStringLiteral("rus+eng");
        const double ox = (deskewed.width() - 640.0) * 0.5;
        const double oy = (deskewed.height() - 480.0) * 0.5;
        AiOcrTextBox tb;
        tb.text = QStringLiteral("План 1 этажа");
        tb.pixelRect = QRectF(ox + 162.0, oy + 118.0, 118.0, 42.0);
        tb.confidence = 96.0;
        boxesOut.append(tb);
        return true;
    };

    AiRasterPreprocessResult prep;
    QVERIFY2(AiRasterToCadVectorizer::preprocessImage(base, opts, prep), qPrintable(prep.error));
    QVERIFY(prep.ok);

    QVERIFY2(std::fabs(prep.detectedDeskewDeg - 2.3) <= 0.25,
             qPrintable(QStringLiteral("Expected deskew ~2.3 deg, got %1").arg(prep.detectedDeskewDeg)));
    QVERIFY2(prep.specklesRemoved >= 10,
             qPrintable(QStringLiteral("Expected >=10 speckles removed, got %1").arg(prep.specklesRemoved)));
    QCOMPARE(prep.ocrMaskedBoxes, 1);
    QCOMPARE(prep.ocrBoxes.size(), 1);
    QCOMPARE(prep.ocrLanguage, QStringLiteral("rus+eng"));

    const QRectF ocrRect = prep.ocrBoxes.first().pixelRect;
    int inkInsideOcr = 0;
    for (int y = static_cast<int>(ocrRect.top()) + 2; y <= static_cast<int>(ocrRect.bottom()) - 2; ++y) {
        for (int x = static_cast<int>(ocrRect.left()) + 2; x <= static_cast<int>(ocrRect.right()) - 2; ++x) {
            if (x >= 0 && x < prep.width && y >= 0 && y < prep.height) {
                inkInsideOcr += prep.skeletonMask[static_cast<std::size_t>(y) * static_cast<std::size_t>(prep.width) + static_cast<std::size_t>(x)];
            }
        }
    }
    QCOMPARE(inkInsideOcr, 0);

    int maskFg = 0;
    float maxThick = 0.0f;
    for (std::size_t i = 0; i < prep.binaryMask.size(); ++i) {
        if (prep.binaryMask[i]) ++maskFg;
        if (prep.skeletonMask[i]) {
            maxThick = qMax(maxThick, prep.thicknessMapPx[i]);
        }
    }
    QVERIFY(prep.skeletonPixels > 400);
    QVERIFY(prep.skeletonPixels < maskFg / 2);
    QVERIFY2(maxThick >= 4.0f, qPrintable(QStringLiteral("Expected thick wall >=4px, got %1").arg(maxThick)));
}

void tst_AiScanAndPointCloud::testW5201InvalidInputOomGuardAndCancellation()
{
    AiRasterVectorizeOptions opts;
    AiRasterPreprocessResult prep;

    QVERIFY(!AiRasterToCadVectorizer::preprocessImage(QImage(), opts, prep));
    QVERIFY(!prep.ok);
    QVERIFY(!prep.error.isEmpty());

    QImage small(64, 64, QImage::Format_Grayscale8);
    small.fill(255);
    AiRasterVectorizeOptions badOpts = opts;
    badOpts.dpi = -10.0;
    QVERIFY(!AiRasterToCadVectorizer::preprocessImage(small, badOpts, prep));
    QVERIFY(!prep.error.isEmpty());

    QImage big(800, 400, QImage::Format_Grayscale8);
    big.fill(255);
    {
        QPainter p(&big);
        p.setPen(QPen(Qt::black, 4));
        p.drawRect(50, 50, 700, 300);
    }
    AiRasterVectorizeOptions capOpts = opts;
    capOpts.enableOcr = false;
    capOpts.maxDimensionPx = 400;
    capOpts.dpi = 300.0;
    QVERIFY(AiRasterToCadVectorizer::preprocessImage(big, capOpts, prep));
    QCOMPARE(prep.width, 400);
    QCOMPARE(prep.height, 200);
    QVERIFY(std::fabs(prep.effectiveDpi - 150.0) < 1.0);
    QVERIFY(!prep.limitations.isEmpty());

    std::atomic_bool cancelled{true};
    AiToolCancelScope scope(&cancelled);
    QVERIFY(!AiRasterToCadVectorizer::preprocessImage(big, opts, prep));
    QVERIFY(!prep.ok);
    QVERIFY(prep.error.contains(QStringLiteral("остановлена")));
}

void tst_AiScanAndPointCloud::testW5202VectorizeSkewedFlangeWallsDashedArcsAndDwgCoreRoundtrip()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // 1000 x 700 px at 254 DPI (10 px = 1 mm on paper), drawingScale = 10 -> 1 px = 1 mm in model!
    const int w = 1000;
    const int h = 700;
    QImage scan(w, h, QImage::Format_Grayscale8);
    scan.fill(246);

    {
        QPainter p(&scan);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.translate(w * 0.5, h * 0.5);
        p.rotate(2.3);
        p.translate(-w * 0.5, -h * 0.5);

        // Thick outer wall rectangle: 500 x 300 px -> 500 x 300 mm
        p.setPen(QPen(QColor(15, 15, 15), 6.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(80, 80, 500, 300));

        // Thin inner horizontal dimension/partition line
        p.setPen(QPen(QColor(20, 20, 20), 2.0));
        p.drawLine(QPointF(80, 230), QPointF(580, 230));

        // Regular dashed axis line below the rectangle (6 dashes of 28 px with 16 px gaps)
        p.setPen(QPen(QColor(20, 20, 20), 2.0));
        for (int i = 0; i < 6; ++i) {
            const double x0 = 100.0 + i * 44.0;
            p.drawLine(QPointF(x0, 440.0), QPointF(x0 + 28.0, 440.0));
        }

        // Flange assembly on the right: outer circle R=90 px, inner bore R=38 px, plus 4 bolt holes R=12 px
        p.setPen(QPen(QColor(15, 15, 15), 4.0));
        p.drawEllipse(QPointF(770.0, 260.0), 90.0, 90.0);
        p.setPen(QPen(QColor(15, 15, 15), 3.0));
        p.drawEllipse(QPointF(770.0, 260.0), 38.0, 38.0);
        p.setPen(QPen(QColor(20, 20, 20), 2.0));
        p.drawEllipse(QPointF(770.0 + 64.0, 260.0), 12.0, 12.0);
        p.drawEllipse(QPointF(770.0 - 64.0, 260.0), 12.0, 12.0);

        // Partial 120-degree arc at bottom-right (R=70 px)
        p.setPen(QPen(QColor(20, 20, 20), 3.0));
        p.drawArc(QRectF(700.0, 440.0, 140.0, 140.0), 20 * 16, 120 * 16);
    }

    // Add salt noise
    for (int i = 0; i < 20; ++i) {
        scan.setPixelColor(15 + (i * 19) % 45, 500 + (i * 17) % 120, QColor(0, 0, 0));
    }

    const QString pngPath = tmpDir.filePath(QStringLiteral("flange_scan.png"));
    QVERIFY(scan.save(pngPath, "PNG"));
    const QString dxfPath = tmpDir.filePath(QStringLiteral("flange_scan.dxf"));

    AiRasterVectorizeOptions opts;
    opts.dpi = 254.0;
    opts.drawingScale = 10.0; // 25.4 / 254 * 10 = 1.0 mm/px
    opts.enableDeskew = true;
    opts.enableSpeckleRemoval = true;
    opts.enableOcr = true;
    opts.customOcrCallback = [](const QImage &deskewed,
                                QList<AiOcrTextBox> &boxesOut,
                                QString &langOut,
                                QString &errOut) -> bool {
        Q_UNUSED(errOut)
        langOut = QStringLiteral("rus+eng");
        AiOcrTextBox tb;
        tb.text = QStringLiteral("Фланец Ду100");
        tb.pixelRect = QRectF(deskewed.width() * 0.1, deskewed.height() * 0.85, 160.0, 26.0);
        boxesOut.append(tb);
        return true;
    };

    AiRasterVectorizeResult vec;
    QVERIFY2(AiRasterToCadVectorizer::vectorizeImageFile(pngPath, dxfPath, opts, vec), qPrintable(vec.error));
    QVERIFY(vec.ok);
    QVERIFY(QFileInfo::exists(dxfPath));

    QVERIFY2(std::fabs(vec.detectedDeskewDeg - 2.3) <= 0.3,
             qPrintable(QStringLiteral("deskew_deg=%1").arg(vec.detectedDeskewDeg)));
    QVERIFY2(vec.lines.size() >= 5,
             qPrintable(QStringLiteral("Expected >=5 lines, got %1").arg(vec.lines.size())));
    QVERIFY2(vec.circles.size() >= 3,
             qPrintable(QStringLiteral("Expected >=3 circles (outer+inner+bolts), got %1").arg(vec.circles.size())));
    QVERIFY2(vec.arcs.size() >= 1,
             qPrintable(QStringLiteral("Expected >=1 arc, got %1").arg(vec.arcs.size())));
    QVERIFY2(vec.dashedChainsDetected >= 1,
             qPrintable(QStringLiteral("Expected >=1 dashed chain, got %1").arg(vec.dashedChainsDetected)));
    QCOMPARE(vec.texts.size(), 1);

    // Check outer flange circle radius (~90 mm) and inner bore radius (~38 mm)
    bool foundOuterFlange = false;
    bool foundInnerBore = false;
    for (const AiRasterCadCircle &c : vec.circles) {
        if (std::fabs(c.radius - 90.0) <= 3.5) foundOuterFlange = true;
        if (std::fabs(c.radius - 38.0) <= 3.0) foundInnerBore = true;
    }
    QVERIFY2(foundOuterFlange, "Outer flange circle R=90mm not found within 3.5mm tolerance");
    QVERIFY2(foundInnerBore, "Inner bore circle R=38mm not found within 3.0mm tolerance");

    // Check thick outer wall horizontal ~500 mm and vertical ~300 mm on SCAN_THICK
    bool foundThick500 = false;
    bool foundThick300 = false;
    bool foundThin = false;
    bool foundDashed = false;
    for (const AiRasterCadLine &l : vec.lines) {
        const double len = std::hypot(l.p2.x() - l.p1.x(), l.p2.y() - l.p1.y());
        if (l.layer == QLatin1String("SCAN_THICK")) {
            if (std::fabs(len - 500.0) <= 12.0) foundThick500 = true;
            if (std::fabs(len - 300.0) <= 12.0) foundThick300 = true;
        } else if (l.layer == QLatin1String("SCAN_THIN")) {
            foundThin = true;
        } else if (l.layer == QLatin1String("SCAN_DASHED")) {
            foundDashed = true;
        }
    }
    QVERIFY2(foundThick500, "Expected ~500mm thick wall line on SCAN_THICK");
    QVERIFY2(foundThick300, "Expected ~300mm thick wall line on SCAN_THICK");
    QVERIFY2(foundThin, "Expected thin line on SCAN_THIN");
    QVERIFY2(foundDashed, "Expected dashed line on SCAN_DASHED");

    // Verify DXF opens cleanly in AiDwgCore and preserves CIRCLE, ARC, LINE, UTF-8 TEXT, layers, and editability!
    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        const QJsonObject insp = inspectDxf(dxfPath);
        QVERIFY2(!insp.contains(QStringLiteral("error")) && insp.value(QStringLiteral("total_entities")).toInt() > 0,
                 qPrintable(QString::fromUtf8(QJsonDocument(insp).toJson(QJsonDocument::Compact))));
        QCOMPARE(insp.value(QStringLiteral("dwg_version")).toString(), QStringLiteral("AC1021"));
        QVERIFY2(extractEntityTypeCount(dxfPath, "Line") >= 5,
                 qPrintable(QStringLiteral("AiDwgCore Line count=%1").arg(extractEntityTypeCount(dxfPath, "Line"))));
        QVERIFY2(extractEntityTypeCount(dxfPath, "Circle") >= 3,
                 qPrintable(QStringLiteral("AiDwgCore Circle count=%1").arg(extractEntityTypeCount(dxfPath, "Circle"))));
        QVERIFY2(extractEntityTypeCount(dxfPath, "Arc") >= 1,
                 qPrintable(QStringLiteral("AiDwgCore Arc count=%1").arg(extractEntityTypeCount(dxfPath, "Arc"))));
        QVERIFY(layerEntityCount(insp, "SCAN_THICK") >= 4);
        QVERIFY(layerEntityCount(insp, "SCAN_CIRCLES") >= 4);
        QVERIFY(layerEntityCount(insp, "SCAN_DASHED") >= 1);
        QVERIFY(layerEntityCount(insp, "SCAN_TEXT") == 1);
        // Perimeter of 500x300 thick wall = 1600 mm
        const double thickLen = layerTotalLength(insp, "SCAN_THICK");
        QStringList lineDbg;
        for (const auto &l : vec.lines) {
            lineDbg << QStringLiteral("%1:(%2,%3)->(%4,%5)len=%6:th=%7")
                           .arg(l.layer)
                           .arg(l.p1.x(), 0, 'f', 0).arg(l.p1.y(), 0, 'f', 0)
                           .arg(l.p2.x(), 0, 'f', 0).arg(l.p2.y(), 0, 'f', 0)
                           .arg(std::hypot(l.p2.x()-l.p1.x(), l.p2.y()-l.p1.y()), 0, 'f', 1)
                           .arg(l.thicknessPx, 0, 'f', 2);
        }
        QVERIFY2(std::fabs(thickLen - 1600.0) <= 60.0,
                 qPrintable(QStringLiteral("Expected SCAN_THICK total_length ~1600 mm, got %1; lines=[%2]").arg(thickLen).arg(lineDbg.join(QStringLiteral(", ")))));
        // Verify UTF-8 Cyrillic OCR text survived roundtrip
        bool foundCyrillic = false;
        for (const QJsonValue &tv : insp.value(QStringLiteral("texts")).toArray()) {
            if (tv.toObject().value(QStringLiteral("text")).toString().contains(QStringLiteral("Фланец Ду100"))) {
                foundCyrillic = true;
            }
        }
        QVERIFY2(foundCyrillic, "Cyrillic OCR text 'Фланец Ду100' missing in AiDwgCore inspection");

        // Verify editability via modifyDwgGeometry (add entity to our AC1021 DXF)
        const QString editedDxf = tmpDir.filePath(QStringLiteral("flange_edited.dxf"));
        const QJsonObject modRes = AiDwgEngine::modifyDwgGeometry(QJsonObject{
            {QStringLiteral("file_path"), dxfPath},
            {QStringLiteral("output_path"), editedDxf},
            {QStringLiteral("also_render_preview"), false},
            {QStringLiteral("operations"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("action"), QStringLiteral("add")},
                    {QStringLiteral("entities"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("line")},
                            {QStringLiteral("layer"), QStringLiteral("SCAN_THIN")},
                            {QStringLiteral("x1"), 0.0}, {QStringLiteral("y1"), 0.0},
                            {QStringLiteral("x2"), 100.0}, {QStringLiteral("y2"), 0.0}
                        }
                    }}
                }
            }}
        });
        QVERIFY2(modRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(modRes).toJson(QJsonDocument::Compact))));
        QVERIFY(QFileInfo::exists(editedDxf));
    }
}

void tst_AiScanAndPointCloud::testW5202ReferenceSpanCalibrationAndOverwriteGuard()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    QImage img(400, 260, QImage::Format_Grayscale8);
    img.fill(255);
    {
        QPainter p(&img);
        p.setPen(QPen(Qt::black, 4));
        p.drawRect(50, 50, 200, 100); // 200 x 100 px
    }

    // Calibrate: 200 px == 6000 mm -> expect 6000 x 3000 mm rectangle!
    AiRasterVectorizeOptions opts;
    opts.enableOcr = false;
    opts.enableDeskew = false;
    opts.referenceSpanPx = 200.0;
    opts.referenceLengthMm = 6000.0;

    AiRasterVectorizeResult vec;
    QVERIFY2(AiRasterToCadVectorizer::vectorizeImage(img, opts, vec), qPrintable(vec.error));
    QVERIFY(std::fabs(vec.mmPerPixel - 30.0) < 0.01);
    QVERIFY2(std::fabs(vec.modelExtentsMm.width() - 6000.0) <= 180.0,
             qPrintable(QStringLiteral("width=%1").arg(vec.modelExtentsMm.width())));
    QVERIFY2(std::fabs(vec.modelExtentsMm.height() - 3000.0) <= 180.0,
             qPrintable(QStringLiteral("height=%1").arg(vec.modelExtentsMm.height())));

    const QString outDxf = tmpDir.filePath(QStringLiteral("cal.dxf"));
    QString err;
    QVERIFY2(AiRasterToCadVectorizer::writeDxf(vec, outDxf, false, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(outDxf));

    // Second write with allowOverwrite=false must refuse without clobbering
    QVERIFY(!AiRasterToCadVectorizer::writeDxf(vec, outDxf, false, &err));
    QVERIFY(!err.isEmpty());

    // Blank image fails cleanly when writing DXF
    QImage blank(128, 128, QImage::Format_Grayscale8);
    blank.fill(255);
    AiRasterVectorizeResult emptyVec;
    QVERIFY(AiRasterToCadVectorizer::vectorizeImage(blank, opts, emptyVec));
    QVERIFY(!emptyVec.hasGeometry());
    QVERIFY(!AiRasterToCadVectorizer::writeDxf(emptyVec, tmpDir.filePath(QStringLiteral("empty.dxf")), true, &err));
}

void tst_AiScanAndPointCloud::testW5203PdfRasterScanFallbackAndInspectPdfBooklet()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Build a 100x70 mm scanned PDF page containing a skewed 2.3 deg noisy raster engineering drawing:
    // At 300 DPI, 100x70 mm is 1181x827 px (11.811 px/mm on paper). With 1:10 scale, 50mm on paper = 500mm in model.
    const int w = 1181;
    const int h = 827;
    QImage scan(w, h, QImage::Format_Grayscale8);
    scan.fill(248);
    {
        QPainter p(&scan);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.translate(w * 0.5, h * 0.5);
        p.rotate(2.3);
        p.translate(-w * 0.5, -h * 0.5);

        // 50mm x 30mm on paper -> 590.5 x 354.3 px -> at 1:10 scale = 500 x 300 mm in model!
        p.setPen(QPen(QColor(15, 15, 15), 7.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(100.0, 120.0, 591.0, 354.0));

        // Flange circles on the right: R = 10mm paper (118 px -> 100 mm model), inner R = 4.5mm (53 px -> 45 mm model)
        p.setPen(QPen(QColor(15, 15, 15), 5.0));
        p.drawEllipse(QPointF(920.0, 320.0), 118.0, 118.0);
        p.setPen(QPen(QColor(15, 15, 15), 4.0));
        p.drawEllipse(QPointF(920.0, 320.0), 53.0, 53.0);
    }
    for (int i = 0; i < 16; ++i) {
        scan.setPixelColor(20 + (i * 17) % 40, 620 + (i * 19) % 100, QColor(0, 0, 0));
    }

    const QString scanPdfPath = tmpDir.filePath(QStringLiteral("scanned_sheet.pdf"));
    writeRasterScanPdf(scanPdfPath, scan, QSizeF(100.0, 70.0));
    QVERIFY(QFileInfo::exists(scanPdfPath));

    // 1) Default strict mode (vectorizeRasterScans = false): detects scan, does NOT invent DXF
    {
        AiPdfVectorRequest req;
        req.pdfPath = scanPdfPath;
        req.pageNumber = 1;
        req.drawingScale = 10.0;
        req.vectorizeRasterScans = false;
        AiPdfVectorPage page;
        QVERIFY2(AiPdfVectorExtractor::extractPage(req, page), qPrintable(page.error));
        QVERIFY(page.ok);
        QVERIFY(page.isRasterOnlyScan);
        QVERIFY(!page.rasterVectorized);
        QVERIFY(page.entities.isEmpty());
        QString writeErr;
        QVERIFY(!AiPdfVectorExtractor::writeDxf(page, tmpDir.filePath(QStringLiteral("strict.dxf")), true, &writeErr));
    }

    // 2) Raster fallback enabled (vectorizeRasterScans = true) on AiPdfVectorExtractor
    const QString fallbackDxf = tmpDir.filePath(QStringLiteral("scanned_fallback.dxf"));
    {
        AiPdfVectorRequest req;
        req.pdfPath = scanPdfPath;
        req.pageNumber = 1;
        req.drawingScale = 10.0;
        req.vectorizeRasterScans = true;
        req.rasterVectorizeDpi = 300;
        req.rasterOptions.customOcrCallback = [](const QImage &deskewed,
                                                 QList<AiOcrTextBox> &boxesOut,
                                                 QString &langOut,
                                                 QString &errOut) -> bool {
            Q_UNUSED(errOut)
            langOut = QStringLiteral("rus");
            AiOcrTextBox tb;
            tb.text = QStringLiteral("Скан лист 1");
            tb.pixelRect = QRectF(deskewed.width() * 0.1, deskewed.height() * 0.85, 180.0, 28.0);
            boxesOut.append(tb);
            return true;
        };

        AiPdfVectorPage page;
        QVERIFY2(AiPdfVectorExtractor::extractPage(req, page), qPrintable(page.error));
        QVERIFY(page.ok);
        QVERIFY(page.isRasterOnlyScan);
        QVERIFY(page.rasterVectorized);
        QCOMPARE(page.textSource, QStringLiteral("raster_ocr"));

        const QJsonObject stats = page.statsJson();
        QVERIFY(stats.value(QStringLiteral("raster_vectorized")).toBool());
        const QJsonObject rv = stats.value(QStringLiteral("raster_vectorization")).toObject();
        QVERIFY2(std::fabs(rv.value(QStringLiteral("deskew_deg")).toDouble() - 2.3) <= 0.35,
                 qPrintable(QString::fromUtf8(QJsonDocument(rv).toJson(QJsonDocument::Compact))));
        QVERIFY(rv.value(QStringLiteral("lines")).toInt() >= 4);
        QVERIFY(rv.value(QStringLiteral("circles")).toInt() >= 2);
        QCOMPARE(rv.value(QStringLiteral("ocr_texts")).toInt(), 1);

        QString writeErr;
        QVERIFY2(AiPdfVectorExtractor::writeDxf(page, fallbackDxf, true, &writeErr), qPrintable(writeErr));
        QVERIFY(QFileInfo::exists(fallbackDxf));

        // Verify outer circle radius ~100 mm and thick rectangle perimeter ~1600 mm via AiDwgCore
        bool foundR100 = false;
        for (const AiRasterCadCircle &c : page.rasterVectorization.circles) {
            if (std::fabs(c.radius - 100.0) <= 4.5) foundR100 = true;
        }
        QVERIFY2(foundR100, "Expected ~100 mm outer flange circle from 300 DPI PDF scan");

        if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
            const QJsonObject insp = inspectDxf(fallbackDxf);
            QVERIFY2(insp.value(QStringLiteral("total_entities")).toInt() >= 6,
                     qPrintable(QString::fromUtf8(QJsonDocument(insp).toJson(QJsonDocument::Compact))));
            QVERIFY(extractEntityTypeCount(fallbackDxf, "Line") >= 4);
            QVERIFY(extractEntityTypeCount(fallbackDxf, "Circle") >= 2);
            const double thickLen = layerTotalLength(insp, "SCAN_THICK");
            QVERIFY2(std::fabs(thickLen - 1600.0) <= 90.0,
                     qPrintable(QStringLiteral("Expected SCAN_THICK ~1600 mm, got %1").arg(thickLen)));
        }
    }

    // 3) End-to-end AiCadOfficeEngine::inspectPdfBooklet with vectorize_raster_scan=true
    const QString bookletDxf = tmpDir.filePath(QStringLiteral("booklet_scan.dxf"));
    {
        const QJsonObject res = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
            {QStringLiteral("file_path"), scanPdfPath},
            {QStringLiteral("export_dxf_path"), bookletDxf},
            {QStringLiteral("export_page"), 1},
            {QStringLiteral("drawing_scale"), QStringLiteral("1:10")},
            {QStringLiteral("vectorize_raster_scan"), true},
            {QStringLiteral("overwrite_dest"), true}
        });
        QVERIFY2(res.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact))));
        const QJsonObject body = res.value(QStringLiteral("result")).toObject();
        const QJsonObject ve = body.value(QStringLiteral("vector_export")).toObject();
        QVERIFY(ve.value(QStringLiteral("dxf_created")).toBool());
        QVERIFY(ve.value(QStringLiteral("raster_vectorized")).toBool());
        QVERIFY(ve.contains(QStringLiteral("raster_vectorization")));
        QVERIFY(QFileInfo::exists(bookletDxf));
    }

    // 4) Direct JPG file vectorizeImageFile + missing file error handling
    {
        const QString jpgPath = tmpDir.filePath(QStringLiteral("direct_scan.jpg"));
        QVERIFY(scan.save(jpgPath, "JPEG", 92));
        const QString jpgDxf = tmpDir.filePath(QStringLiteral("direct_scan.dxf"));
        AiRasterVectorizeOptions opts;
        opts.dpi = 300.0;
        opts.drawingScale = 10.0;
        opts.enableOcr = false;
        AiRasterVectorizeResult res;
        QVERIFY2(AiRasterToCadVectorizer::vectorizeImageFile(jpgPath, jpgDxf, opts, res), qPrintable(res.error));
        QVERIFY(QFileInfo::exists(jpgDxf));
        QVERIFY(res.lines.size() >= 4);
        QVERIFY(res.circles.size() >= 2);

        // Missing file returns false with clear error
        AiRasterVectorizeResult badRes;
        QVERIFY(!AiRasterToCadVectorizer::vectorizeImageFile(tmpDir.filePath(QStringLiteral("nope.png")), jpgDxf, opts, badRes));
        QVERIFY(!badRes.ok);
        QVERIFY(!badRes.error.isEmpty());
    }
}

void tst_AiScanAndPointCloud::testW5204Las12And14GeodeticVoxelOutlierAndPlaneDetection()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const auto roomPts = generateSyntheticRoomCloud(500000.0, 6100000.0, 0.0, true);
    QVERIFY(roomPts.size() > 10000);

    // 1) ASPRS LAS 1.2 (PDRF 2 with RGB + Classification + geodetic offset X=500000, Y=6100000)
    const QString las12Path = tmpDir.filePath(QStringLiteral("room_v12.las"));
    QVERIFY(writeSyntheticLas(las12Path, roomPts, 2, 2));

    AiPointCloudLoadOptions opts;
    opts.voxelSizeM = 0.04;
    opts.enableOutlierRemoval = true;
    opts.outlierRadiusM = 0.25;
    opts.outlierMinNeighbors = 3;
    opts.detectHorizontalPlanes = true;

    AiPointCloudData cloud12;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(las12Path, opts, cloud12), qPrintable(cloud12.error));
    QVERIFY(cloud12.ok);
    QCOMPARE(cloud12.format, QStringLiteral("las"));
    QCOMPARE(cloud12.lasVersionMajor, 1);
    QCOMPARE(cloud12.lasVersionMinor, 2);
    QCOMPARE(cloud12.lasPointFormat, 2);
    QCOMPARE(cloud12.rawPointCount, static_cast<std::uint64_t>(roomPts.size()));
    QVERIFY(cloud12.hasRgb);
    QVERIFY(cloud12.hasClassification);
    QVERIFY2(std::fabs(cloud12.originShiftX - 500000.0) <= 5.0,
             qPrintable(QStringLiteral("originShiftX=%1").arg(cloud12.originShiftX)));
    QVERIFY2(std::fabs(cloud12.originShiftY - 6100000.0) <= 5.0,
             qPrintable(QStringLiteral("originShiftY=%1").arg(cloud12.originShiftY)));
    QVERIFY2(cloud12.outliersRemoved >= static_cast<int>(roomPts.size() / 40),
             qPrintable(QStringLiteral("Expected many outliers removed, got %1").arg(cloud12.outliersRemoved)));
    QVERIFY(cloud12.hasFloorPlane);
    QVERIFY(cloud12.hasCeilingPlane);
    QVERIFY2(std::fabs(cloud12.floorZ - 0.0) <= 0.05,
             qPrintable(QStringLiteral("floorZ=%1").arg(cloud12.floorZ)));
    QVERIFY2(std::fabs(cloud12.ceilingZ - 3.0) <= 0.05,
             qPrintable(QStringLiteral("ceilingZ=%1").arg(cloud12.ceilingZ)));

    // 2) ASPRS LAS 1.4 (PDRF 7 with 64-bit extended point count, RGB, full 8-bit Classification)
    const QString las14Path = tmpDir.filePath(QStringLiteral("room_v14.las"));
    QVERIFY(writeSyntheticLas(las14Path, roomPts, 4, 7));

    AiPointCloudData cloud14;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(las14Path, opts, cloud14), qPrintable(cloud14.error));
    QVERIFY(cloud14.ok);
    QCOMPARE(cloud14.lasVersionMajor, 1);
    QCOMPARE(cloud14.lasVersionMinor, 4);
    QCOMPARE(cloud14.lasPointFormat, 7);
    QCOMPARE(cloud14.rawPointCount, static_cast<std::uint64_t>(roomPts.size()));
    QVERIFY(cloud14.hasRgb);
    QVERIFY(cloud14.hasFloorPlane && std::fabs(cloud14.floorZ - 0.0) <= 0.05);
    QVERIFY(cloud14.hasCeilingPlane && std::fabs(cloud14.ceilingZ - 3.0) <= 0.05);
    // Double precision preserved: room span after outlier removal is ~6.0 x 4.2 x 3.0 m
    QVERIFY2(std::fabs((cloud14.maxX - cloud14.minX) - 6.0) <= 0.6,
             qPrintable(QStringLiteral("spanX=%1").arg(cloud14.maxX - cloud14.minX)));
    QVERIFY2(std::fabs((cloud14.maxY - cloud14.minY) - 4.2) <= 0.6,
             qPrintable(QStringLiteral("spanY=%1").arg(cloud14.maxY - cloud14.minY)));
}

void tst_AiScanAndPointCloud::testW5204PlyAsciiBinaryXyzPtsErrorsAndCancellation()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const auto pts = generateSyntheticRoomCloud(0.0, 0.0, 0.0, false);

    // 1) ASCII PLY
    const QString asciiPly = tmpDir.filePath(QStringLiteral("room_ascii.ply"));
    {
        QFile f(asciiPly);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray out;
        out += "ply\nformat ascii 1.0\n";
        out += "element vertex " + QByteArray::number(static_cast<qint64>(pts.size())) + "\n";
        out += "property float x\nproperty float y\nproperty float z\n";
        out += "property uchar red\nproperty uchar green\nproperty uchar blue\nend_header\n";
        for (const auto &p : pts) {
            out += QByteArray::number(p.x, 'f', 4) + ' ' + QByteArray::number(p.y, 'f', 4) + ' ' +
                   QByteArray::number(p.z, 'f', 4) + ' ' + QByteArray::number(p.r) + ' ' +
                   QByteArray::number(p.g) + ' ' + QByteArray::number(p.b) + '\n';
        }
        QCOMPARE(f.write(out), out.size());
    }

    AiPointCloudLoadOptions opts;
    opts.voxelSizeM = 0.04;
    opts.enableOutlierRemoval = false;

    AiPointCloudData plyAsciiCloud;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(asciiPly, opts, plyAsciiCloud), qPrintable(plyAsciiCloud.error));
    QCOMPARE(plyAsciiCloud.format, QStringLiteral("ply"));
    QCOMPARE(plyAsciiCloud.rawPointCount, static_cast<std::uint64_t>(pts.size()));
    QVERIFY(plyAsciiCloud.hasRgb);
    QVERIFY(plyAsciiCloud.hasFloorPlane && std::fabs(plyAsciiCloud.floorZ - 0.0) <= 0.05);
    QVERIFY(plyAsciiCloud.hasCeilingPlane && std::fabs(plyAsciiCloud.ceilingZ - 3.0) <= 0.05);

    // 2) Binary little-endian PLY
    const QString binPly = tmpDir.filePath(QStringLiteral("room_bin.ply"));
    {
        QFile f(binPly);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QByteArray hdr;
        hdr += "ply\nformat binary_little_endian 1.0\n";
        hdr += "element vertex " + QByteArray::number(static_cast<qint64>(pts.size())) + "\n";
        hdr += "property double x\nproperty double y\nproperty double z\n";
        hdr += "property uchar r\nproperty uchar g\nproperty uchar b\nend_header\n";
        QCOMPARE(f.write(hdr), hdr.size());
        QByteArray rec(27, '\0');
        for (const auto &p : pts) {
            writeLe<double>(rec, 0, p.x);
            writeLe<double>(rec, 8, p.y);
            writeLe<double>(rec, 16, p.z);
            rec[24] = static_cast<char>(p.r);
            rec[25] = static_cast<char>(p.g);
            rec[26] = static_cast<char>(p.b);
            QCOMPARE(f.write(rec), rec.size());
        }
    }
    AiPointCloudData plyBinCloud;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(binPly, opts, plyBinCloud), qPrintable(plyBinCloud.error));
    QCOMPARE(plyBinCloud.rawPointCount, static_cast<std::uint64_t>(pts.size()));
    QVERIFY(plyBinCloud.hasCeilingPlane && std::fabs(plyBinCloud.ceilingZ - 3.0) <= 0.05);

    // 3) XYZ and PTS
    const QString xyzPath = tmpDir.filePath(QStringLiteral("room.xyz"));
    const QString ptsPath = tmpDir.filePath(QStringLiteral("room.pts"));
    {
        QFile fx(xyzPath), fp(ptsPath);
        QVERIFY(fx.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(fp.open(QIODevice::WriteOnly | QIODevice::Truncate));
        fp.write(QByteArray::number(static_cast<qint64>(pts.size())) + "\n");
        for (const auto &p : pts) {
            const QByteArray xyzLine = QByteArray::number(p.x, 'f', 4) + ' ' +
                                       QByteArray::number(p.y, 'f', 4) + ' ' +
                                       QByteArray::number(p.z, 'f', 4);
            fx.write(xyzLine + " 120 140 160\n");
            fp.write(xyzLine + " 0.8 120 140 160\n");
        }
    }
    AiPointCloudData xyzCloud, ptsCloud;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(xyzPath, opts, xyzCloud), qPrintable(xyzCloud.error));
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(ptsPath, opts, ptsCloud), qPrintable(ptsCloud.error));
    QCOMPARE(xyzCloud.rawPointCount, static_cast<std::uint64_t>(pts.size()));
    QCOMPARE(ptsCloud.rawPointCount, static_cast<std::uint64_t>(pts.size()));
    QVERIFY(xyzCloud.hasRgb && ptsCloud.hasRgb);

    // 4) Damaged LAS header, truncated LAS file, truncated PLY, and AiToolCancellation
    const QString badMagicLas = tmpDir.filePath(QStringLiteral("bad_magic.las"));
    {
        QFile f(badMagicLas);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(300, 'X'));
    }
    AiPointCloudData errCloud;
    QVERIFY(!AiPointCloudSlicer::loadPointCloud(badMagicLas, opts, errCloud));
    QVERIFY(!errCloud.ok && !errCloud.error.isEmpty());

    const QString truncLas = tmpDir.filePath(QStringLiteral("truncated.las"));
    QVERIFY(writeSyntheticLas(truncLas, pts, 2, 0));
    QVERIFY(QFile::resize(truncLas, 227 + 40)); // Header claims thousands of points, file has only 2
    QVERIFY(!AiPointCloudSlicer::loadPointCloud(truncLas, opts, errCloud));
    QVERIFY(!errCloud.ok && errCloud.error.contains(QStringLiteral("усечён")));

    // Truncated binary PLY
    const QString truncPly = tmpDir.filePath(QStringLiteral("trunc.ply"));
    QVERIFY(QFile::copy(binPly, truncPly));
    QVERIFY(QFile::resize(truncPly, 260));
    QVERIFY(!AiPointCloudSlicer::loadPointCloud(truncPly, opts, errCloud));
    QVERIFY(!errCloud.ok && errCloud.error.contains(QStringLiteral("усечён")));

    // Cancellation
    std::atomic_bool cancelled{true};
    AiToolCancelScope scope(&cancelled);
    QVERIFY(!AiPointCloudSlicer::loadPointCloud(xyzPath, opts, errCloud));
    QVERIFY(!errCloud.ok && errCloud.error.contains(QStringLiteral("остановлена")));
}

void tst_AiScanAndPointCloud::testW5205FloorplanSliceRansacDoorwayDxfAndVisionPng()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // Synthetic LAS 1.4 room 6.0 x 4.2 x 3.0 m with 0.9 m doorway on south wall, column, 5% outliers, geodetic X=500000
    const auto roomPts = generateSyntheticRoomCloud(500000.0, 6100000.0, 0.0, true);
    const QString lasPath = tmpDir.filePath(QStringLiteral("floorplan_room_v14.las"));
    QVERIFY(writeSyntheticLas(lasPath, roomPts, 4, 7));

    AiPointCloudLoadOptions loadOpts;
    loadOpts.voxelSizeM = 0.03;
    loadOpts.enableOutlierRemoval = true;
    loadOpts.outlierRadiusM = 0.25;
    loadOpts.outlierMinNeighbors = 3;
    loadOpts.detectHorizontalPlanes = true;

    AiPointCloudData cloud;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(lasPath, loadOpts, cloud), qPrintable(cloud.error));
    QVERIFY(cloud.hasFloorPlane && std::fabs(cloud.floorZ - 0.0) <= 0.05);
    QVERIFY(cloud.hasCeilingPlane && std::fabs(cloud.ceilingZ - 3.0) <= 0.05);

    // Horizontal plan slice at automatic height (floorZ + 1.2 m)
    AiPointCloudSliceOptions sliceOpts;
    sliceOpts.mode = AiPointCloudSliceOptions::Mode::HorizontalPlan;
    sliceOpts.sliceThicknessM = 0.30;
    sliceOpts.ransacInlierDistM = 0.04;
    sliceOpts.maxContiguousGapM = 0.35; // Preserves 0.9 m doorway!

    AiPointCloudSliceResult slice;
    QVERIFY2(AiPointCloudSlicer::extractSlice(cloud, sliceOpts, slice), qPrintable(slice.error));
    QVERIFY(slice.ok);
    QVERIFY2(std::fabs(slice.sliceHeightM - 1.2) <= 0.08,
             qPrintable(QStringLiteral("sliceHeightM=%1").arg(slice.sliceHeightM)));
    QVERIFY2(slice.extractedSegments.size() >= 5,
             qPrintable(QStringLiteral("Expected >=5 wall segments (4 walls + doorway split + column), got %1")
                            .arg(slice.extractedSegments.size())));

    // Inspect extracted walls: north ~6.0 m, west ~4.2 m, east ~4.2 m, and doorway preserved on south wall!
    bool foundNorth6m = false;
    bool foundWest42m = false;
    bool foundEast42m = false;
    bool doorwayBridged = false;
    int southParts = 0;

    // Account for floor(minX) origin shift: room sits near (dx0..dx0+6.0, dy0..dy0+4.2)
    const double roomX0 = 500000.0 - cloud.originShiftX;
    const double roomY0 = 6100000.0 - cloud.originShiftY;

    for (const AiPointCloudSegment2D &s : slice.extractedSegments) {
        const double len = std::hypot(s.p2.x() - s.p1.x(), s.p2.y() - s.p1.y());
        const double midX = 0.5 * (s.p1.x() + s.p2.x());
        const double midY = 0.5 * (s.p1.y() + s.p2.y());
        const double loX = qMin(s.p1.x(), s.p2.x());
        const double hiX = qMax(s.p1.x(), s.p2.x());

        if (std::fabs(midY - (roomY0 + 4.2)) <= 0.15 && std::fabs(len - 6.0) <= 0.35) foundNorth6m = true;
        if (std::fabs(midX - (roomX0 + 0.0)) <= 0.15 && std::fabs(len - 4.2) <= 0.35) foundWest42m = true;
        if (std::fabs(midX - (roomX0 + 6.0)) <= 0.15 && std::fabs(len - 4.2) <= 0.35) foundEast42m = true;
        if (std::fabs(midY - (roomY0 + 0.0)) <= 0.15 && len >= 1.8) {
            ++southParts;
            if (loX < (roomX0 + 2.65) && hiX > (roomX0 + 3.25)) {
                doorwayBridged = true;
            }
        }
    }
    QVERIFY2(foundNorth6m, "North 6.0 m wall not extracted");
    QVERIFY2(foundWest42m, "West 4.2 m wall not extracted");
    QVERIFY2(foundEast42m, "East 4.2 m wall not extracted");
    QVERIFY2(southParts >= 2, qPrintable(QStringLiteral("Expected >=2 south wall parts around doorway, got %1").arg(southParts)));
    QVERIFY2(!doorwayBridged, "0.9 m doorway on south wall must NOT be bridged by a single wall line");

    // Export AC1021 DXF and verify via AiDwgCore!
    const QString planDxf = tmpDir.filePath(QStringLiteral("room_floorplan.dxf"));
    QString err;
    QVERIFY2(AiPointCloudSlicer::writeSliceDxf(slice, planDxf, true, 2000, true, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(planDxf));

    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        const QJsonObject insp = inspectDxf(planDxf);
        QVERIFY2(!insp.contains(QStringLiteral("error")) && insp.value(QStringLiteral("total_entities")).toInt() > 10,
                 qPrintable(QString::fromUtf8(QJsonDocument(insp).toJson(QJsonDocument::Compact))));
        QCOMPARE(insp.value(QStringLiteral("dwg_version")).toString(), QStringLiteral("AC1021"));
        QVERIFY(layerEntityCount(insp, "PC_WALL_CONTOURS") >= 5);
        QVERIFY(layerEntityCount(insp, "PC_SLICE_SAMPLES") > 50);
        QVERIFY(layerEntityCount(insp, "PC_ELEVATION_GRID") >= 1);
        QVERIFY(extractEntityTypeCount(planDxf, "Line") >= 5);
        // Perimeter minus 0.9m door = 2*(6+4.2)-0.9 = 19.5 m = 19500 mm (+ optional column 1600 mm = ~21100 mm)
        const double wallLenMm = layerTotalLength(insp, "PC_WALL_CONTOURS");
        QVERIFY2(wallLenMm >= 18500.0 && wallLenMm <= 23000.0,
                 qPrintable(QStringLiteral("PC_WALL_CONTOURS total_length=%1 mm").arg(wallLenMm)));
    }

    // Render 2D Vision density heatmap PNG with overlaid RANSAC walls
    const QString planPng = tmpDir.filePath(QStringLiteral("room_floorplan_density.png"));
    QVERIFY2(AiPointCloudSlicer::renderSlicePreviewPng(slice, planPng, 1200, 900, true, &err), qPrintable(err));
    QVERIFY(QFileInfo(planPng).size() > 5000);
    QImage loadedPng(planPng);
    QVERIFY(!loadedPng.isNull());
    QCOMPARE(loadedPng.width(), 1200);
    QCOMPARE(loadedPng.height(), 900);

    // Verify orange RANSAC wall overlay pixels and cyan/amber density pixels are present
    int orangePx = 0, cyanPx = 0;
    for (int y = 60; y < loadedPng.height() - 60; ++y) {
        const QRgb *row = reinterpret_cast<const QRgb *>(loadedPng.constScanLine(y));
        for (int x = 60; x < loadedPng.width() - 40; ++x) {
            const int r = qRed(row[x]), g = qGreen(row[x]), b = qBlue(row[x]);
            if (r > 210 && g > 80 && g < 160 && b < 80) ++orangePx;
            if (b > 140 && g > 110 && r < 140) ++cyanPx;
        }
    }
    QVERIFY2(orangePx > 500, qPrintable(QStringLiteral("Expected orange RANSAC wall overlay pixels, got %1").arg(orangePx)));
    QVERIFY2(cyanPx > 200, qPrintable(QStringLiteral("Expected cyan density heatmap pixels, got %1").arg(cyanPx)));

    // Overwrite guard when allowOverwrite=false
    QVERIFY(!AiPointCloudSlicer::writeSliceDxf(slice, planDxf, false, 1000, true, &err));
    QVERIFY(!AiPointCloudSlicer::renderSlicePreviewPng(slice, planPng, 800, 600, false, &err));
}

void tst_AiScanAndPointCloud::testW5205VerticalProfileSliceDxfAndVisionPng()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    const auto roomPts = generateSyntheticRoomCloud(0.0, 0.0, 0.0, false);
    const QString lasPath = tmpDir.filePath(QStringLiteral("profile_room.las"));
    QVERIFY(writeSyntheticLas(lasPath, roomPts, 2, 0));

    AiPointCloudLoadOptions loadOpts;
    loadOpts.voxelSizeM = 0.03;
    loadOpts.enableOutlierRemoval = false;
    loadOpts.detectHorizontalPlanes = true;

    AiPointCloudData cloud;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(lasPath, loadOpts, cloud), qPrintable(cloud.error));

    // Vertical profile along Y=2.2 m from X=0 to X=6.0 m (cuts floor Z=0, ceiling Z=3, west/east walls, column)
    AiPointCloudSliceOptions profOpts;
    profOpts.mode = AiPointCloudSliceOptions::Mode::VerticalProfile;
    profOpts.profileStart = QPointF(0.0, 2.2);
    profOpts.profileEnd = QPointF(6.0, 2.2);
    profOpts.profileCorridorHalfWidthM = 0.35;
    profOpts.ransacInlierDistM = 0.04;

    AiPointCloudSliceResult prof;
    QVERIFY2(AiPointCloudSlicer::extractSlice(cloud, profOpts, prof), qPrintable(prof.error));
    QVERIFY(prof.ok);
    QVERIFY(prof.extractedSegments.size() >= 4);

    bool foundFloorSeg = false;
    bool foundCeilingSeg = false;
    for (const AiPointCloudSegment2D &s : prof.extractedSegments) {
        const double len = std::hypot(s.p2.x() - s.p1.x(), s.p2.y() - s.p1.y());
        const double midZ = 0.5 * (s.p1.y() + s.p2.y());
        if (std::fabs(midZ - 0.0) <= 0.12 && len >= 4.5) foundFloorSeg = true;
        if (std::fabs(midZ - 3.0) <= 0.12 && len >= 4.5) foundCeilingSeg = true;
    }
    QVERIFY2(foundFloorSeg, "Expected floor line Z=0.0 in vertical section profile");
    QVERIFY2(foundCeilingSeg, "Expected ceiling line Z=3.0 in vertical section profile");

    const QString profDxf = tmpDir.filePath(QStringLiteral("room_section.dxf"));
    const QString profPng = tmpDir.filePath(QStringLiteral("room_section.png"));
    QString err;
    QVERIFY2(AiPointCloudSlicer::writeSliceDxf(prof, profDxf, true, 1500, true, &err), qPrintable(err));
    QVERIFY2(AiPointCloudSlicer::renderSlicePreviewPng(prof, profPng, 1000, 700, true, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(profDxf));
    QVERIFY(QFileInfo(profPng).size() > 3000);

    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        const QJsonObject insp = inspectDxf(profDxf);
        QVERIFY(layerEntityCount(insp, "PC_SECTION_PROFILE") >= 4);
        QVERIFY(layerEntityCount(insp, "PC_ELEVATION_GRID") >= 2);
    }

    // Zero-length profile axis fails cleanly
    AiPointCloudSliceOptions badProf = profOpts;
    badProf.profileEnd = badProf.profileStart;
    AiPointCloudSliceResult badRes;
    QVERIFY(!AiPointCloudSlicer::extractSlice(cloud, badProf, badRes));
    QVERIFY(!badRes.ok && !badRes.error.isEmpty());

    // Cancellation during extractSlice
    std::atomic_bool cancelled{true};
    AiToolCancelScope scope(&cancelled);
    QVERIFY(!AiPointCloudSlicer::extractSlice(cloud, profOpts, badRes));
    QVERIFY(!badRes.ok && badRes.error.contains(QStringLiteral("остановлено")));
}

void tst_AiScanAndPointCloud::testW5206DoubleSidedWallPairingLas12AndPlyXyzEndToEnd()
{
    QTemporaryDir tmpDir;
    QVERIFY(tmpDir.isValid());

    // 1) Synthetic LAS 1.2 (PDRF 3: GPS time + RGB + Classification) with a 0.25 m thick double-sided wall
    //    (inner face y=0.0, outer face y=-0.25, length 5.0 m) + return wall + floor Z=0 + ceiling Z=2.8
    std::vector<SynthPt3D> pts;
    pts.reserve(8000);
    for (double x = 0.0; x <= 5.001; x += 0.15) {
        for (double y = -0.25; y <= 3.001; y += 0.15) {
            pts.push_back(SynthPt3D{x, y, 0.0, 2, 180, 180, 180});
            pts.push_back(SynthPt3D{x, y, 2.8, 6, 210, 210, 210});
        }
    }
    for (double z = 0.2; z <= 2.61; z += 0.12) {
        for (double x = 0.0; x <= 5.001; x += 0.06) {
            pts.push_back(SynthPt3D{x, 0.0, z, 6, 190, 190, 190});
            pts.push_back(SynthPt3D{x, -0.25, z, 6, 190, 190, 190});
        }
        for (double y = 0.0; y <= 3.001; y += 0.06) {
            pts.push_back(SynthPt3D{0.0, y, z, 6, 190, 190, 190});
        }
    }

    const QString las12Path = tmpDir.filePath(QStringLiteral("double_wall_v12_pdrf3.las"));
    QVERIFY(writeSyntheticLas(las12Path, pts, 2, 3));

    AiPointCloudLoadOptions lopts;
    lopts.voxelSizeM = 0.03;
    lopts.enableOutlierRemoval = false;
    AiPointCloudData cloud;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(las12Path, lopts, cloud), qPrintable(cloud.error));
    QCOMPARE(cloud.lasVersionMinor, 2);
    QCOMPARE(cloud.lasPointFormat, 3);
    QVERIFY(cloud.hasFloorPlane && std::fabs(cloud.floorZ - 0.0) <= 0.05);
    QVERIFY(cloud.hasCeilingPlane && std::fabs(cloud.ceilingZ - 2.8) <= 0.05);
    QVERIFY(!cloud.statsJson().value(QStringLiteral("detected_horizontal_planes_z")).toArray().isEmpty());

    AiPointCloudSliceOptions sopts;
    sopts.mode = AiPointCloudSliceOptions::Mode::HorizontalPlan;
    sopts.detectPairedWalls = true;
    sopts.minWallThicknessM = 0.12;
    sopts.maxWallThicknessM = 0.50;

    AiPointCloudSliceResult slice;
    QVERIFY2(AiPointCloudSlicer::extractSlice(cloud, sopts, slice), qPrintable(slice.error));
    QVERIFY2(!slice.wallCenterlines.isEmpty(), "Expected double-sided 0.25 m wall centerline to be detected");
    bool found025Wall = false;
    for (const AiPointCloudSegment2D &cl : slice.wallCenterlines) {
        if (std::fabs(cl.wallThicknessM - 0.25) <= 0.04) found025Wall = true;
    }
    QVERIFY2(found025Wall, "Expected paired wall with thickness ~0.25 m");
    QCOMPARE(slice.statsJson().value(QStringLiteral("wall_centerlines_count")).toInt(), slice.wallCenterlines.size());

    const QString dxf12 = tmpDir.filePath(QStringLiteral("double_wall.dxf"));
    const QString png12 = tmpDir.filePath(QStringLiteral("double_wall.png"));
    QString err;
    QVERIFY2(AiPointCloudSlicer::writeSliceDxf(slice, dxf12, true, 1000, true, &err), qPrintable(err));
    QVERIFY2(AiPointCloudSlicer::renderSlicePreviewPng(slice, png12, 960, 720, true, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(dxf12));
    QVERIFY(QFileInfo(png12).size() > 3000);

    if (!AiDwgEngine::findDwgCoreExe().isEmpty()) {
        const QJsonObject insp = inspectDxf(dxf12);
        QVERIFY(layerEntityCount(insp, "PC_WALL_CONTOURS") >= 3);
    }

    // 2) End-to-end XYZ cloud -> slice -> DXF -> AiDwgCore
    const QString xyzPath = tmpDir.filePath(QStringLiteral("e2e_room.xyz"));
    {
        QFile f(xyzPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        for (const auto &p : pts) {
            f.write(QByteArray::number(p.x, 'f', 4) + ' ' +
                    QByteArray::number(p.y, 'f', 4) + ' ' +
                    QByteArray::number(p.z, 'f', 4) + '\n');
        }
    }
    AiPointCloudData xyzCloud;
    QVERIFY2(AiPointCloudSlicer::loadPointCloud(xyzPath, lopts, xyzCloud), qPrintable(xyzCloud.error));
    AiPointCloudSliceResult xyzSlice;
    QVERIFY2(AiPointCloudSlicer::extractSlice(xyzCloud, sopts, xyzSlice), qPrintable(xyzSlice.error));
    const QString xyzDxf = tmpDir.filePath(QStringLiteral("e2e_xyz.dxf"));
    QVERIFY2(AiPointCloudSlicer::writeSliceDxf(xyzSlice, xyzDxf, true, 500, true, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(xyzDxf));
}

void tst_AiScanAndPointCloud::testW5CrossStreamAgentServiceRasterAndPointCloudTools()
{
    QTemporaryDir rootTmp;
    QVERIFY(rootTmp.isValid());
    const QString wsDir = rootTmp.filePath(QStringLiteral("workspace"));
    const QString tempDir = rootTmp.filePath(QStringLiteral("temp"));
    const QString outsideDir = rootTmp.filePath(QStringLiteral("outside"));
    QVERIFY(QDir().mkpath(wsDir));
    QVERIFY(QDir().mkpath(tempDir));
    QVERIFY(QDir().mkpath(outsideDir));

    AiAgentService svc;
    AiToolExecutionContext ctx = AiToolExecutionContext::makeApprovedPlanAction({wsDir}, false);
    ctx.fileBoundary.enforceBoundaries = true;
    ctx.fileBoundary.allowedReadRoots = {wsDir};
    ctx.fileBoundary.allowedWriteRoots = {wsDir};
    ctx.fileBoundary.workspaceOutputRoot = wsDir;
    ctx.fileBoundary.tempWorkingRoot = tempDir;

    // 1) Direct PNG raster scan -> DXF via AiAgentService::executeTool("inspect_pdf_booklet")
    QImage scanImg(640, 480, QImage::Format_Grayscale8);
    scanImg.fill(252);
    {
        QPainter p(&scanImg);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(QPen(QColor(15, 15, 15), 5.0));
        p.drawRect(QRectF(80.0, 80.0, 320.0, 200.0));
        p.drawEllipse(QPointF(500.0, 220.0), 60.0, 60.0);
    }
    const QString pngIn = QDir(wsDir).filePath(QStringLiteral("flange_sheet.png"));
    const QString dxfOut = QDir(wsDir).filePath(QStringLiteral("flange_sheet.dxf"));
    QVERIFY(scanImg.save(pngIn, "PNG"));

    const QJsonObject rasterRes = svc.executeTool(
        QStringLiteral("inspect_pdf_booklet"),
        QJsonObject{
            {QStringLiteral("file_path"), pngIn},
            {QStringLiteral("export_dxf_path"), dxfOut},
            {QStringLiteral("vectorize_raster_scan"), true},
            {QStringLiteral("raster_dpi"), 254},
            {QStringLiteral("drawing_scale"), QStringLiteral("1:10")}
        },
        ctx);
    QVERIFY2(rasterRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(rasterRes).toJson(QJsonDocument::Compact))));
    const QJsonObject vecExport = rasterRes.value(QStringLiteral("result")).toObject()
                                      .value(QStringLiteral("vector_export")).toObject();
    QVERIFY(vecExport.value(QStringLiteral("dxf_created")).toBool());
    QVERIFY(vecExport.value(QStringLiteral("raster_vectorized")).toBool());
    QVERIFY(QFileInfo::exists(dxfOut));

    // Boundary check: out-of-workspace export_dxf_path must be rejected before creating any file
    const QString blockedDxf = QDir(outsideDir).filePath(QStringLiteral("escape.dxf"));
    const QJsonObject deniedRes = svc.executeTool(
        QStringLiteral("inspect_pdf_booklet"),
        QJsonObject{
            {QStringLiteral("file_path"), pngIn},
            {QStringLiteral("export_dxf_path"), blockedDxf},
            {QStringLiteral("vectorize_raster_scan"), true}
        },
        ctx);
    QVERIFY(!deniedRes.value(QStringLiteral("ok")).toBool());
    QVERIFY(!QFileInfo::exists(blockedDxf));

    // 2) Point cloud LAS 1.4 -> 2D floor-plan DXF + Vision PNG via AiAgentService::executeTool("slice_ifc_to_dwg")
    const auto roomPts = generateSyntheticRoomCloud(0.0, 0.0, 0.0, false);
    const QString lasIn = QDir(wsDir).filePath(QStringLiteral("scan_room.las"));
    const QString sliceDxfOut = QDir(wsDir).filePath(QStringLiteral("scan_room_plan.dxf"));
    QVERIFY(writeSyntheticLas(lasIn, roomPts, 4, 7));

    const QJsonObject pcRes = svc.executeTool(
        QStringLiteral("slice_ifc_to_dwg"),
        QJsonObject{
            {QStringLiteral("file_path"), lasIn},
            {QStringLiteral("output_path"), sliceDxfOut},
            {QStringLiteral("plan_cut_height_m"), 1.2},
            {QStringLiteral("slice_thickness_m"), 0.30},
            {QStringLiteral("also_render_preview"), true}
        },
        ctx);
    QVERIFY2(pcRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(pcRes).toJson(QJsonDocument::Compact))));
    const QJsonObject pcBody = pcRes.value(QStringLiteral("result")).toObject();
    QVERIFY(QFileInfo::exists(sliceDxfOut));
    QVERIFY(pcBody.contains(QStringLiteral("point_cloud")));
    QVERIFY(pcBody.value(QStringLiteral("extracted_segments_count")).toInt() >= 4);
    const QJsonArray visionImgs = pcBody.value(QStringLiteral("_vision_images")).toArray();
    QCOMPARE(visionImgs.size(), 1);
    QVERIFY(visionImgs.first().toString().startsWith(QStringLiteral("data:image/png;base64,")));
}

QTEST_MAIN(tst_AiScanAndPointCloud)
#include "tst_AiScanAndPointCloud.moc"
