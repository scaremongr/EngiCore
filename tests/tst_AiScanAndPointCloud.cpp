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

#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiToolCancellation.h"
#include "documents/AiPdfVectorExtractor.h"
#include "documents/AiRasterToCadVectorizer.h"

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

QTEST_MAIN(tst_AiScanAndPointCloud)
#include "tst_AiScanAndPointCloud.moc"
