#ifndef AIARTIFACTVISUALREVIEWER_H
#define AIARTIFACTVISUALREVIEWER_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

/// Structured visual/deterministic defect reported for a 2D sheet or 3D render (W9-R3-02).
struct AICORE_EXPORT AiVisualReviewDefect
{
    QString code;
    QString severity = QStringLiteral("error"); // "error" | "warning"
    QString message;
    QList<double> bboxNorm; // [x0, y0, x1, y1] in [0..1] image coordinates

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiVisualReviewInput
{
    QString artifactPath;
    QString artifactKind = QStringLiteral("sheet_2d"); // "sheet_2d" | "render_3d"
    QJsonObject qualityReport; // optional DrawingQualityScorer JSON for sheet_2d
    int expectedElementCount = 0;
    int actualElementCount = 0;
    int minQualityScore = 85;
    double maxUniformBgFraction = 0.992;
};

struct AICORE_EXPORT AiVisualReviewReport
{
    QString verdict = QStringLiteral("NEEDS_FIX"); // "PASS" | "NEEDS_FIX"
    QString artifactPath;
    QString artifactKind;
    int imageWidth = 0;
    int imageHeight = 0;
    double foregroundRatio = 0.0;
    bool borderClipped = false;
    bool visionInvoked = false;
    int iterationsUsed = 0;
    QList<AiVisualReviewDefect> defects;
    QList<AiVisualReviewDefect> unresolvedDefects;
    QString summary;

    QJsonObject toJson() const;
};

/// Headless (QtGui/QImage only — zero QtWidgets) two-stage visual reviewer for
/// both 2D drawings (PNG/PDF previews) and 3D renders (IFC/STEP isometrics).
/// Stage 1: deterministic pixel/margin/quality checks.
/// Stage 2: optional Vision callback with bounded repair loop (maxFixIterations = 2).
class AICORE_EXPORT AiArtifactVisualReviewer
{
public:
    using VisionReviewFn = std::function<AiVisualReviewReport(const AiVisualReviewInput &input, int iteration)>;
    using FixArtifactFn = std::function<bool(int iteration, const QList<AiVisualReviewDefect> &defects)>;

    static AiVisualReviewReport reviewArtifact(const AiVisualReviewInput &input,
                                               const VisionReviewFn &visionReview = nullptr,
                                               int iteration = 0);

    static AiVisualReviewReport reviewWithBoundedRepair(const AiVisualReviewInput &input,
                                                        const VisionReviewFn &visionReview,
                                                        const FixArtifactFn &fixFn,
                                                        int maxFixIterations = 2);
};

#endif // AIARTIFACTVISUALREVIEWER_H
