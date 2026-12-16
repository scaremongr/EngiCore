#include "security/AiVisionPrivacyGate.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QPainter>
#include <QSet>

QString AiVisionPrivacyGate::modeToString(AiVisionHandlingMode mode)
{
    switch (mode) {
    case AiVisionHandlingMode::LocalOnlyAnalysis: return QStringLiteral("local_only_analysis");
    case AiVisionHandlingMode::ExcludeVisual: return QStringLiteral("exclude_visual");
    case AiVisionHandlingMode::RedactedCopy: return QStringLiteral("redacted_copy");
    }
    return QStringLiteral("local_only_analysis");
}

QRect AiVisionPrivacyGate::mapUnrotatedRectToRotated(const QRect &unrotatedRect,
                                                     const QSize &unrotatedSize,
                                                     int rotationDegrees,
                                                     int safetyMarginPx)
{
    const int deg = ((rotationDegrees % 360) + 360) % 360;
    const int w = unrotatedSize.width();
    const int h = unrotatedSize.height();
    QRect mapped = unrotatedRect;
    QSize bounds = unrotatedSize;

    if (deg == 90) {
        mapped = QRect(h - (unrotatedRect.y() + unrotatedRect.height()),
                       unrotatedRect.x(),
                       unrotatedRect.height(),
                       unrotatedRect.width());
        bounds = QSize(h, w);
    } else if (deg == 180) {
        mapped = QRect(w - (unrotatedRect.x() + unrotatedRect.width()),
                       h - (unrotatedRect.y() + unrotatedRect.height()),
                       unrotatedRect.width(),
                       unrotatedRect.height());
        bounds = QSize(w, h);
    } else if (deg == 270) {
        mapped = QRect(unrotatedRect.y(),
                       w - (unrotatedRect.x() + unrotatedRect.width()),
                       unrotatedRect.height(),
                       unrotatedRect.width());
        bounds = QSize(h, w);
    }

    if (safetyMarginPx > 0) {
        mapped.adjust(-safetyMarginPx, -safetyMarginPx, safetyMarginPx, safetyMarginPx);
    }
    return mapped.intersected(QRect(QPoint(0, 0), bounds));
}

AiVisionGateResult AiVisionPrivacyGate::processVisualArtifact(const AiVisionArtifactInput &in,
                                                                AiScopedDlpReleaseVault *vault)
{
    AiVisionGateResult res;

    // 1. Always scrub text layer and metadata regardless of whether visual stays local or not
    AiScopedDlpReleaseVault localFallbackVault;
    AiScopedDlpReleaseVault *activeVault = vault ? vault : &localFallbackVault;
    res.sanitizedTextLayer = activeVault->sanitizeText(in.extractedTextLayer);

    QStringList strippedMetaKeys;
    static const QSet<QString> safeMetaKeys = {
        QStringLiteral("page_index"), QStringLiteral("dpi"), QStringLiteral("width_px"), QStringLiteral("height_px")
    };
    for (auto it = in.embeddedMetadata.begin(); it != in.embeddedMetadata.end(); ++it) {
        if (safeMetaKeys.contains(it.key().toLower())) {
            res.sanitizedMetadata.insert(it.key(), it.value());
        } else {
            strippedMetaKeys.append(it.key());
        }
    }
    for (const QString &imgKey : in.sourceImage.textKeys()) {
        if (!strippedMetaKeys.contains(imgKey)) {
            strippedMetaKeys.append(imgKey);
        }
    }
    const bool thumbnailDropped = !in.embeddedThumbnail.isNull();
    res.hasEmbeddedThumbnail = false;

    auto populateManifest = [&](bool visualIncluded, const QJsonArray &redactedArr) {
        QJsonObject m;
        m.insert(QStringLiteral("artifact_id"), in.artifactId);
        m.insert(QStringLiteral("effective_mode"), modeToString(res.effectiveMode));
        m.insert(QStringLiteral("allow_external_send"), res.allowExternalSend);
        m.insert(QStringLiteral("decision_code"), res.decisionCode);
        m.insert(QStringLiteral("rotation_degrees"), in.rotationDegrees);
        m.insert(QStringLiteral("visual_included"), visualIncluded);
        m.insert(QStringLiteral("text_layer_included"), true);
        m.insert(QStringLiteral("redacted_regions"), redactedArr);
        QJsonArray strippedArr;
        for (const QString &k : strippedMetaKeys) {
            strippedArr.append(k);
        }
        m.insert(QStringLiteral("stripped_metadata_keys"), strippedArr);
        m.insert(QStringLiteral("thumbnail_stripped"), thumbnailDropped);
        m.insert(QStringLiteral("sanitized_image_sha256"), QString::fromLatin1(res.sanitizedImageSha256));
        res.userVisibleManifest = m;
    };

    // 2. Respect ExcludeVisual / LocalOnlyAnalysis / uncertain layout or unsupported rotation -> keep visuals local!
    if (in.requestedMode == AiVisionHandlingMode::ExcludeVisual) {
        res.allowExternalSend = false;
        res.effectiveMode = AiVisionHandlingMode::ExcludeVisual;
        res.decisionCode = QStringLiteral("visual_excluded_by_policy");
        res.reason = QStringLiteral("Visual payload excluded; only scrubbed text layer metadata remains.");
        populateManifest(false, QJsonArray{});
        return res;
    }

    if (in.requestedMode == AiVisionHandlingMode::LocalOnlyAnalysis) {
        res.allowExternalSend = false;
        res.effectiveMode = AiVisionHandlingMode::LocalOnlyAnalysis;
        res.decisionCode = QStringLiteral("local_only_vision_policy");
        res.reason = QStringLiteral("Visual artifact restricted to local analysis.");
        populateManifest(false, QJsonArray{});
        return res;
    }

    const int deg = ((in.rotationDegrees % 360) + 360) % 360;
    if (in.sourceImage.isNull() || (deg != 0 && deg != 90 && deg != 180 && deg != 270) || in.layoutCertainty < 0.85) {
        res.allowExternalSend = false;
        res.effectiveMode = AiVisionHandlingMode::LocalOnlyAnalysis;
        res.decisionCode = QStringLiteral("uncertain_visual_kept_local");
        res.reason = QStringLiteral("Visual artifact failed certainty or geometry check; kept strictly local (fail-closed).");
        populateManifest(false, QJsonArray{});
        return res;
    }

    // 3. Build brand-new ARGB32 canvas (guaranteed zero inherited text chunks/EXIF/thumbnails)
    //    and paint source pixels + solid redaction boxes
    QImage clean(in.sourceImage.size(), QImage::Format_ARGB32);
    clean.fill(Qt::white);
    const QSize unrotSize = in.unrotatedSize.isValid()
        ? in.unrotatedSize
        : ((deg == 90 || deg == 270) ? QSize(clean.height(), clean.width()) : clean.size());

    QJsonArray redactedJson;
    {
        QPainter painter(&clean);
        painter.drawImage(0, 0, in.sourceImage);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 255));
        for (const AiVisionSensitiveRegion &reg : in.regions) {
            const QRect target = mapUnrotatedRectToRotated(reg.unrotatedRect, unrotSize, deg, 2);
            if (!target.isEmpty()) {
                painter.drawRect(target);
                ++res.redactedRegionCount;
                redactedJson.append(QJsonObject{
                    {QStringLiteral("category"), reg.category},
                    {QStringLiteral("x"), target.x()},
                    {QStringLiteral("y"), target.y()},
                    {QStringLiteral("w"), target.width()},
                    {QStringLiteral("h"), target.height()}
                });
            }
        }
    }

    // Re-encode PNG cleanly without calling setText(), stripping all prior metadata chunks
    QByteArray pngBytes;
    {
        QBuffer buf(&pngBytes);
        buf.open(QIODevice::WriteOnly);
        clean.save(&buf, "PNG");
    }
    res.sanitizedPngBytes = pngBytes;
    res.sanitizedImage.loadFromData(pngBytes, "PNG");
    res.sanitizedImageSha256 = QCryptographicHash::hash(pngBytes, QCryptographicHash::Sha256).toHex();
    res.allowExternalSend = true;
    res.effectiveMode = AiVisionHandlingMode::RedactedCopy;
    res.decisionCode = QStringLiteral("redacted_visual_approved");
    res.reason = QStringLiteral("Sensitive stamp/signature zones redacted and metadata/thumbnails stripped.");
    populateManifest(true, redactedJson);
    return res;
}
