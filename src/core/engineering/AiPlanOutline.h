#ifndef AIPLANOUTLINE_H
#define AIPLANOUTLINE_H

// Outer outline of a storey from the axes of its walls: the base of the exported slabs and roofs. Internal to AiCore.

#include "twin/AiBuildingIr.h"

#include <QList>

struct AiPlanEdge
{
    AiPoint2dMm a;
    AiPoint2dMm b;
    double halfMm = 0.0; // half thickness of the wall
};

using AiPlanPolygon = QList<AiPoint2dMm>; // counter-clockwise, without a repeated last point

struct AiPlanOutline
{
    QList<AiPlanPolygon> axes;  // along the wall axes
    QList<AiPlanPolygon> faces; // moved outwards by the half thickness of each wall and `offsetMm`
    bool isEmpty() const { return faces.isEmpty(); }
};

/// Outer loops of the graph of wall axes. Free ends and walls standing alone do not enclose anything and are ignored;
/// a wall that stops at the face of another one is taken to its axis.
AiPlanOutline aiPlanOutline(const QList<AiPlanEdge> &edges, double offsetMm);

/// True when a part of the segment lies on one of the loops.
bool aiLiesOnLoops(const QList<AiPlanPolygon> &loops, const AiPoint2dMm &a, const AiPoint2dMm &b);

double aiPolygonAreaMm2(const AiPlanPolygon &polygon); // positive for counter-clockwise
double aiPolygonPerimeterMm(const AiPlanPolygon &polygon);
bool aiPolygonContains(const AiPlanPolygon &polygon, const AiPoint2dMm &p);
AiPlanPolygon aiClippedByRect(const AiPlanPolygon &polygon, const AiRectMm &rect);
/// Without repeated points and points on a straight line.
AiPlanPolygon aiSimplifiedPolygon(const AiPlanPolygon &polygon);
bool aiPolygonIsSimple(const AiPlanPolygon &polygon);

#endif // AIPLANOUTLINE_H
