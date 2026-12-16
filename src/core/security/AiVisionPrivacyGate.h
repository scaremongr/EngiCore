#ifndef AIVISIONPRIVACYGATE_H
#define AIVISIONPRIVACYGATE_H

#include "AiCore_global.h"
#include "security/AiScopedDlpReleaseVault.h"

#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QSize>
#include <QString>

enum class AiVisionHandlingMode {
    LocalOnlyAnalysis = 0,
    ExcludeVisual,
    RedactedCopy
};

struct AICORE_EXPORT AiVisionSensitiveRegion {
    QRect unrotatedRect;
    QString category; // e.g. "stamp", "signature", "client_logo", "coordinates"
    double confidence = 1.0;
};

struct AICORE_EXPORT AiVisionArtifactInput {
    QString artifactId;
    QImage sourceImage;              // Page/crop already in stored orientation
    QSize unrotatedSize;             // Original page dimensions before rotationDegrees
    int rotationDegrees = 0;         // Supported: 0, 90, 180, 270 clockwise
    QList<AiVisionSensitiveRegion> regions;
    QString extractedTextLayer;
    QJsonObject embeddedMetadata;
    QImage embeddedThumbnail;
    double layoutCertainty = 1.0;    // < 0.85 triggers fail-closed LocalOnlyAnalysis
    AiVisionHandlingMode requestedMode = AiVisionHandlingMode::RedactedCopy;
};

struct AICORE_EXPORT AiVisionGateResult {
    bool allowExternalSend = false;
    AiVisionHandlingMode effectiveMode = AiVisionHandlingMode::LocalOnlyAnalysis;
    QString decisionCode;
    QString reason;
    QImage sanitizedImage;
    QByteArray sanitizedPngBytes;
    QByteArray sanitizedImageSha256;
    QString sanitizedTextLayer;
    QJsonObject sanitizedMetadata;
    bool hasEmbeddedThumbnail = false;
    int redactedRegionCount = 0;
    QJsonObject userVisibleManifest;
};

/// SEC07 Vision privacy policy gate for original pages, crops, and derived renders:
///   - Chooses between LocalOnlyAnalysis, ExcludeVisual, or approved RedactedCopy.
///   - Applies rotation-aware (0/90/180/270) redaction over stamps, signatures, and secret blocks.
///   - Strips embedded image metadata, thumbnails, and sensitive text-layer tokens.
///   - Fails closed (keeps visuals strictly local) when layout certainty is below threshold.
class AICORE_EXPORT AiVisionPrivacyGate
{
public:
    static QRect mapUnrotatedRectToRotated(const QRect &unrotatedRect,
                                           const QSize &unrotatedSize,
                                           int rotationDegrees,
                                           int safetyMarginPx = 2);

    static AiVisionGateResult processVisualArtifact(const AiVisionArtifactInput &in,
                                                    AiScopedDlpReleaseVault *vault = nullptr);

    static QString modeToString(AiVisionHandlingMode mode);
};

#endif // AIVISIONPRIVACYGATE_H
