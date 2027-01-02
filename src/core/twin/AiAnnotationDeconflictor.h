#ifndef AIANNOTATIONDECONFLICTOR_H
#define AIANNOTATIONDECONFLICTOR_H

#include "AiCore_global.h"
#include "twin/AiLayout2dEngine.h"

#include <QList>

struct AICORE_EXPORT AiAnnotationDeconflictReport
{
    int movedCount = 0;
    int remainingOverlaps = 0;
    int fixedLeadersCount = 0;
};

/// Domain-neutral 2D annotation & callout leader deconflictor (W9-R2-02).
/// Separates overlapping text/tag bounding boxes and hard obstacles using
/// concentric candidate rings + pairwise repulsion, and orders leader shelves
/// monotonically to eliminate line crossings without losing anchor bindings.
class AICORE_EXPORT AiAnnotationDeconflictor
{
public:
    static AiAnnotationDeconflictReport deconflictAnnotations(
        QList<AiAnnotationItem2d> &annotations,
        const QList<AiRectMm> &hardObstacles,
        double paddingMm = 0.0,
        int maxIterations = 24);

    static int deconflictLeaderShelves(
        QList<AiLayoutSpecialElement2d> &specialElements,
        double minGapMm = 12.0);
};

#endif // AIANNOTATIONDECONFLICTOR_H
