#ifndef AIWINDOWSOCR_H
#define AIWINDOWSOCR_H

#include "AiCore_global.h"

#include <QImage>
#include <QList>
#include <QRectF>
#include <QString>

struct AICORE_EXPORT AiOcrTextBox
{
    QString text;
    QRectF pixelRect;
    double confidence = -1.0;
};

/// Native offline OCR via Windows 10/11 WinRT (Windows.Media.Ocr).
/// Zero external executables, zero Python, 100% local / NDA-safe.
class AICORE_EXPORT AiWindowsOcr
{
public:
    /// Recognize text with line bounding boxes in input image pixel coordinates.
    static bool recognizeImageDetailed(const QImage &image,
                                       QList<AiOcrTextBox> &outBoxes,
                                       QString &outText,
                                       QString *usedLanguage = nullptr,
                                       QString *errOut = nullptr);

    /// Recognize text from a QImage. Prefers Russian ("ru") when installed,
    /// falling back to the user profile OCR languages or English.
    static bool recognizeImage(const QImage &image,
                               QString &outText,
                               QString *usedLanguage = nullptr,
                               QString *errOut = nullptr);

    /// Check if at least one Windows OCR language pack is available on this PC.
    static bool isAvailable(QString *languagesOut = nullptr);
};

#endif // AIWINDOWSOCR_H
