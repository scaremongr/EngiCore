#ifndef AIISO286_H
#define AIISO286_H

#include <QString>

// ISO 286-1/-2 (GOST 25346, GOST 25347) limits and fits. A class or a size without a value in the standard gives an error.
struct Iso286DeviationResult
{
    bool ok = false;
    QString error;
    double nominalMm = 0.0;
    bool isHole = false;
    QString letter;
    int grade = 0; // -1 = IT01, 0 = IT0, 1..18 = IT1..IT18
    double itUm = 0.0;
    double upperUm = 0.0; // ES of a hole, es of a shaft
    double lowerUm = 0.0; // EI of a hole, ei of a shaft
};

Iso286DeviationResult computeIso286Class(double nominalMm, const QString& toleranceClass);

// Standard tolerance in micrometres, 0 when the standard has none.
double iso286StandardToleranceUm(double nominalMm, int grade);

// Tolerance unit i (up to 500 mm) or I (above) in micrometres for the geometric mean of the nominal size range.
double iso286ToleranceUnitUm(double nominalMm);

#endif // AIISO286_H
