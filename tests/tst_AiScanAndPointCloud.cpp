#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QTemporaryDir>
#include <QtMath>
#include <QtTest/QtTest>
#include <atomic>

#include "AiToolCancellation.h"
#include "documents/AiRasterToCadVectorizer.h"

class tst_AiScanAndPointCloud : public QObject
{
    Q_OBJECT

private slots:
    void testW5201SauvolaUnevenLightingSpecklesDeskewOcrMaskAndSkeleton();
    void testW5201InvalidInputOomGuardAndCancellation();
};

void tst_AiScanAndPointCloud::testW5201SauvolaUnevenLightingSpecklesDeskewOcrMaskAndSkeleton()
{
    // 1) Synthesize an unevenly lit, skewed (2.3 deg) drawing with thick/thin lines,
    //    salt speckles, and a text region to be masked by OCR.
    const int w = 640;
    const int h = 480;
    QImage base(w, h, QImage::Format_Grayscale8);
    // Uneven illumination gradient from bright top-left (248) to shadowed bottom-right (150)
    for (int y = 0; y < h; ++y) {
        uchar *row = base.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const double gx = static_cast<double>(x) / w;
            const double gy = static_cast<double>(y) / h;
            row[x] = static_cast<uchar>(qBound(135, qRound(248.0 - 55.0 * gx - 48.0 * gy), 255));
        }
    }

    // Draw rotated rectangle (thick 6px wall) + inner thin 2px line + text placeholder block
    {
        QPainter p(&base);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.translate(w * 0.5, h * 0.5);
        p.rotate(2.3); // clockwise 2.3 deg skew
        p.translate(-w * 0.5, -h * 0.5);

        p.setPen(QPen(QColor(20, 20, 20), 6.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(100, 90, 440, 300));

        p.setPen(QPen(QColor(25, 25, 25), 2.0));
        p.drawLine(QPointF(100, 240), QPointF(540, 240));

        // Synthetic glyph-like strokes inside an OCR area (160..280, 120..160)
        p.setPen(QPen(QColor(20, 20, 20), 2.0));
        for (int gx = 170; gx <= 260; gx += 15) {
            p.drawLine(QPointF(gx, 125), QPointF(gx, 152));
            p.drawLine(QPointF(gx, 125), QPointF(gx + 8, 138));
        }
    }

    // Inject 18 isolated 1..2 px salt-noise speckles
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
    // Provide deterministic OCR callback locating the text box on the deskewed image
    opts.customOcrCallback = [](const QImage &deskewed,
                                QList<AiOcrTextBox> &boxesOut,
                                QString &langOut,
                                QString &errOut) -> bool {
        Q_UNUSED(errOut)
        langOut = QStringLiteral("rus+eng");
        // Since image expanded slightly on rotation, place box relative to image center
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

    // Deskew accuracy within 0.25 deg of 2.3 deg
    QVERIFY2(std::fabs(prep.detectedDeskewDeg - 2.3) <= 0.25,
             qPrintable(QStringLiteral("Expected deskew ~2.3 deg, got %1").arg(prep.detectedDeskewDeg)));
    QVERIFY2(prep.specklesRemoved >= 10,
             qPrintable(QStringLiteral("Expected >=10 speckles removed, got %1").arg(prep.specklesRemoved)));
    QCOMPARE(prep.ocrMaskedBoxes, 1);
    QCOMPARE(prep.ocrBoxes.size(), 1);
    QCOMPARE(prep.ocrLanguage, QStringLiteral("rus+eng"));

    // Verify OCR box region is cleared in binaryMask & skeletonMask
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

    // Verify skeleton thinned significantly compared to raw thick walls and preserves thickness distinction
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

    // 1) Null image must fail cleanly
    QVERIFY(!AiRasterToCadVectorizer::preprocessImage(QImage(), opts, prep));
    QVERIFY(!prep.ok);
    QVERIFY(!prep.error.isEmpty());

    // 2) Invalid dpi/scale
    QImage small(64, 64, QImage::Format_Grayscale8);
    small.fill(255);
    AiRasterVectorizeOptions badOpts = opts;
    badOpts.dpi = -10.0;
    QVERIFY(!AiRasterToCadVectorizer::preprocessImage(small, badOpts, prep));
    QVERIFY(!prep.error.isEmpty());

    // 3) OOM guard downscale adjusts effectiveDpi proportionally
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

    // 4) Cancellation via AiToolCancellation
    std::atomic_bool cancelled{true};
    AiToolCancelScope scope(&cancelled);
    QVERIFY(!AiRasterToCadVectorizer::preprocessImage(big, opts, prep));
    QVERIFY(!prep.ok);
    QVERIFY(prep.error.contains(QStringLiteral("остановлена")));
}

QTEST_MAIN(tst_AiScanAndPointCloud)
#include "tst_AiScanAndPointCloud.moc"
