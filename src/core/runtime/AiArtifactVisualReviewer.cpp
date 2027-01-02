#include "runtime/AiArtifactVisualReviewer.h"

#include <QColor>
#include <QFileInfo>
#include <QImage>

#include <algorithm>
#include <cmath>

namespace {

bool isNearColor(const QColor &a, const QColor &b, int tol = 14)
{
    return std::abs(a.red() - b.red()) <= tol &&
           std::abs(a.green() - b.green()) <= tol &&
           std::abs(a.blue() - b.blue()) <= tol;
}

bool hasErrorDefect(const QList<AiVisualReviewDefect> &defects)
{
    for (const AiVisualReviewDefect &d : defects) {
        if (d.severity != QLatin1String("warning")) {
            return true;
        }
    }
    return false;
}

} // namespace

QJsonObject AiVisualReviewDefect::toJson() const
{
    QJsonArray bb;
    for (double v : bboxNorm) bb.append(v);
    return QJsonObject{
        {QStringLiteral("code"), code},
        {QStringLiteral("severity"), severity},
        {QStringLiteral("message"), message},
        {QStringLiteral("bbox_norm"), bb}
    };
}

QJsonObject AiVisualReviewReport::toJson() const
{
    QJsonArray defs, unres;
    for (const AiVisualReviewDefect &d : defects) defs.append(d.toJson());
    for (const AiVisualReviewDefect &d : unresolvedDefects) unres.append(d.toJson());
    return QJsonObject{
        {QStringLiteral("verdict"), verdict},
        {QStringLiteral("artifact_path"), artifactPath},
        {QStringLiteral("artifact_kind"), artifactKind},
        {QStringLiteral("image_width"), imageWidth},
        {QStringLiteral("image_height"), imageHeight},
        {QStringLiteral("foreground_ratio"), foregroundRatio},
        {QStringLiteral("border_clipped"), borderClipped},
        {QStringLiteral("vision_invoked"), visionInvoked},
        {QStringLiteral("iterations_used"), iterationsUsed},
        {QStringLiteral("defects"), defs},
        {QStringLiteral("unresolved_defects"), unres},
        {QStringLiteral("summary"), summary}
    };
}

AiVisualReviewReport AiArtifactVisualReviewer::reviewArtifact(const AiVisualReviewInput &input,
                                                              const VisionReviewFn &visionReview,
                                                              int iteration)
{
    AiVisualReviewReport rep;
    rep.artifactPath = input.artifactPath;
    rep.artifactKind = input.artifactKind.trimmed().isEmpty()
        ? QStringLiteral("sheet_2d")
        : input.artifactKind.trimmed().toLower();
    rep.iterationsUsed = iteration;

    auto addDefect = [&](const QString &code, const QString &sev, const QString &msg, const QList<double> &bbox) {
        rep.defects.append(AiVisualReviewDefect{code, sev, msg, bbox});
    };

    if (input.artifactPath.trimmed().isEmpty() || !QFileInfo::exists(input.artifactPath)) {
        addDefect(QStringLiteral("missing_artifact"), QStringLiteral("error"),
                  QStringLiteral("Artifact file does not exist: %1").arg(input.artifactPath),
                  {0.0, 0.0, 1.0, 1.0});
        rep.verdict = QStringLiteral("NEEDS_FIX");
        rep.unresolvedDefects = rep.defects;
        rep.summary = QStringLiteral("Artifact file missing.");
        return rep;
    }

    const QImage img(input.artifactPath);
    if (img.isNull() || img.width() < 16 || img.height() < 16) {
        addDefect(QStringLiteral("invalid_image"), QStringLiteral("error"),
                  QStringLiteral("Image failed to decode or is too small."),
                  {0.0, 0.0, 1.0, 1.0});
        rep.verdict = QStringLiteral("NEEDS_FIX");
        rep.unresolvedDefects = rep.defects;
        rep.summary = QStringLiteral("Invalid image.");
        return rep;
    }

    rep.imageWidth = img.width();
    rep.imageHeight = img.height();

    // Sample all 4 corners to handle both flat white sheets and vertical studio backdrop gradients
    // emitted by AiIfc3dSceneRenderer, while still catching clipped foreground at any edge/corner.
    const QColor c00 = img.pixelColor(0, 0);
    const QColor c10 = img.pixelColor(img.width() - 1, 0);
    const QColor c01 = img.pixelColor(0, img.height() - 1);
    const QColor c11 = img.pixelColor(img.width() - 1, img.height() - 1);
    const bool useVerticalGradient = isNearColor(c00, c10, 14) &&
                                     isNearColor(c01, c11, 14) &&
                                     isNearColor(c00, c01, 40);
    QColor bgTop = c00;
    QColor bgBot = c00;
    if (useVerticalGradient) {
        bgTop = QColor((c00.red() + c10.red()) / 2,
                       (c00.green() + c10.green()) / 2,
                       (c00.blue() + c10.blue()) / 2);
        bgBot = QColor((c01.red() + c11.red()) / 2,
                       (c01.green() + c11.green()) / 2,
                       (c01.blue() + c11.blue()) / 2);
    } else {
        const QColor corners[4] = {c00, c10, c01, c11};
        QColor majorityBg = c00;
        int bestMatches = 0;
        for (int i = 0; i < 4; ++i) {
            int matches = 0;
            for (int j = 0; j < 4; ++j) {
                if (isNearColor(corners[i], corners[j], 14)) ++matches;
            }
            if (matches > bestMatches) {
                bestMatches = matches;
                majorityBg = corners[i];
            }
        }
        bgTop = majorityBg;
        bgBot = majorityBg;
    }

    const int stepX = std::max(1, img.width() / 240);
    const int stepY = std::max(1, img.height() / 180);
    qint64 totalSamples = 0;
    qint64 fgSamples = 0;
    int minFgX = img.width(), maxFgX = -1;
    int minFgY = img.height(), maxFgY = -1;
    bool touchesLeft = false, touchesRight = false, touchesTop = false, touchesBottom = false;

    for (int y = 0; y < img.height(); y += stepY) {
        const double t = (img.height() > 1)
            ? (static_cast<double>(y) / static_cast<double>(img.height() - 1))
            : 0.0;
        const QColor bgRow(
            static_cast<int>(std::lround((1.0 - t) * bgTop.red() + t * bgBot.red())),
            static_cast<int>(std::lround((1.0 - t) * bgTop.green() + t * bgBot.green())),
            static_cast<int>(std::lround((1.0 - t) * bgTop.blue() + t * bgBot.blue())));
        for (int x = 0; x < img.width(); x += stepX) {
            ++totalSamples;
            const QColor px = img.pixelColor(x, y);
            if (!isNearColor(px, bgRow, 14)) {
                ++fgSamples;
                minFgX = std::min(minFgX, x);
                maxFgX = std::max(maxFgX, x);
                minFgY = std::min(minFgY, y);
                maxFgY = std::max(maxFgY, y);
                if (x == 0) touchesLeft = true;
                if (x + stepX >= img.width()) touchesRight = true;
                if (y == 0) touchesTop = true;
                if (y + stepY >= img.height()) touchesBottom = true;
            }
        }
    }

    rep.foregroundRatio = (totalSamples > 0) ? (static_cast<double>(fgSamples) / static_cast<double>(totalSamples)) : 0.0;
    const double uniformBgFraction = 1.0 - rep.foregroundRatio;
    const QList<double> fgBbox = (fgSamples > 0)
        ? QList<double>{
              static_cast<double>(minFgX) / img.width(),
              static_cast<double>(minFgY) / img.height(),
              static_cast<double>(maxFgX + 1) / img.width(),
              static_cast<double>(maxFgY + 1) / img.height()
          }
        : QList<double>{0.0, 0.0, 1.0, 1.0};

    if (fgSamples == 0 || uniformBgFraction >= input.maxUniformBgFraction) {
        addDefect(QStringLiteral("blank_or_empty_image"), QStringLiteral("error"),
                  QStringLiteral("Image appears blank/empty (foreground ratio = %1).").arg(rep.foregroundRatio, 0, 'f', 4),
                  {0.0, 0.0, 1.0, 1.0});
    } else if (touchesLeft || touchesRight || touchesTop || touchesBottom) {
        rep.borderClipped = true;
        addDefect(QStringLiteral("border_clipping"), QStringLiteral("error"),
                  QStringLiteral("Foreground content touches image border (possible frame/model clipping)."),
                  fgBbox);
    }

    // Quality report deterministic checks for 2D sheets
    if (rep.artifactKind == QLatin1String("sheet_2d") && !input.qualityReport.isEmpty()) {
        const QJsonObject &qr = input.qualityReport;
        if (qr.contains(QStringLiteral("score"))) {
            const int score = qr.value(QStringLiteral("score")).toInt(0);
            if (score < input.minQualityScore) {
                addDefect(QStringLiteral("low_quality_score"), QStringLiteral("error"),
                          QStringLiteral("Drawing quality score %1 < %2.").arg(score).arg(input.minQualityScore),
                          {0.0, 0.0, 1.0, 1.0});
            }
        }
        const int col = qr.value(QStringLiteral("paper_space_collisions")).toInt(0);
        if (col > 0) {
            addDefect(QStringLiteral("paper_space_collisions"), QStringLiteral("error"),
                      QStringLiteral("Detected %1 paper-space collisions.").arg(col),
                      {0.05, 0.05, 0.95, 0.95});
        }
        const int ov = qr.value(QStringLiteral("overlapping_dimensions")).toInt(0);
        if (ov > 0) {
            addDefect(QStringLiteral("overlapping_dimensions"), QStringLiteral("error"),
                      QStringLiteral("Detected %1 overlapping dimension labels.").arg(ov),
                      {0.05, 0.05, 0.95, 0.95});
        }
        const int cross = qr.value(QStringLiteral("geometry_text_crossings")).toInt(0);
        if (cross > 0) {
            addDefect(QStringLiteral("geometry_text_crossings"), QStringLiteral("warning"),
                      QStringLiteral("Detected %1 geometry-text crossings.").arg(cross),
                      {0.05, 0.05, 0.95, 0.95});
        }
    }

    // Element completeness check (especially useful for 3D renders)
    if (input.expectedElementCount > 0 && input.actualElementCount < input.expectedElementCount) {
        addDefect(QStringLiteral("incomplete_elements"), QStringLiteral("error"),
                  QStringLiteral("Rendered element count %1 < expected %2.")
                      .arg(input.actualElementCount)
                      .arg(input.expectedElementCount),
                  fgBbox);
    }

    // Stage 2: optional Vision review callback
    if (visionReview) {
        rep.visionInvoked = true;
        const AiVisualReviewReport vrep = visionReview(input, iteration);
        for (const AiVisualReviewDefect &vd : vrep.defects) {
            rep.defects.append(vd);
        }
        if (vrep.verdict.compare(QLatin1String("PASS"), Qt::CaseInsensitive) != 0 && vrep.defects.isEmpty()) {
            addDefect(QStringLiteral("vision_needs_fix"), QStringLiteral("error"),
                      QStringLiteral("Vision reviewer returned NEEDS_FIX."),
                      {0.0, 0.0, 1.0, 1.0});
        }
    }

    if (hasErrorDefect(rep.defects)) {
        rep.verdict = QStringLiteral("NEEDS_FIX");
        rep.unresolvedDefects = rep.defects;
        rep.summary = QStringLiteral("NEEDS_FIX (%1 defect(s))").arg(rep.defects.size());
    } else {
        rep.verdict = QStringLiteral("PASS");
        rep.summary = QStringLiteral("PASS (fg=%1, %2x%3)")
                          .arg(rep.foregroundRatio, 0, 'f', 3)
                          .arg(rep.imageWidth)
                          .arg(rep.imageHeight);
    }
    return rep;
}

AiVisualReviewReport AiArtifactVisualReviewer::reviewWithBoundedRepair(const AiVisualReviewInput &input,
                                                                       const VisionReviewFn &visionReview,
                                                                       const FixArtifactFn &fixFn,
                                                                       int maxFixIterations)
{
    const int cap = std::max(0, maxFixIterations);
    AiVisualReviewReport last = reviewArtifact(input, visionReview, 0);
    if (last.verdict == QLatin1String("PASS") || !fixFn || cap == 0) {
        return last;
    }

    for (int iter = 1; iter <= cap; ++iter) {
        if (!fixFn(iter, last.defects)) {
            break;
        }
        last = reviewArtifact(input, visionReview, iter);
        if (last.verdict == QLatin1String("PASS")) {
            return last;
        }
    }
    // Honest NEEDS_FIX — never emit a silent green when defects remain unresolved.
    last.verdict = QStringLiteral("NEEDS_FIX");
    last.unresolvedDefects = last.defects;
    return last;
}
