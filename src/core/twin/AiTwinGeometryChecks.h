#ifndef AITWINGEOMETRYCHECKS_H
#define AITWINGEOMETRYCHECKS_H

#include "twin/AiBuildingIr.h"

namespace AiTwinGeometryChecks {

/// Contradictions between elements that pass the reference checks: rooms in one place, walls inside each other,
/// openings above the wall, an outer contour with a gap, levels and roof that do not fit.
void run(const AiBuildingIr &ir, AiIrValidationReport &report);

/// W9-R1-03: Domain-neutral verification of 3D constraints[]
/// (clearance, aligned, coaxial, mounted_on, slope, no_clash).
void verify3dConstraints(const AiBuildingIr &ir, AiIrValidationReport &report);

struct DoorSwing {
    bool known = true;      ///< false: the word is not understood
    int side = 0;           ///< +1 left of the wall direction (inwards), -1 the other side, 0 no leaf is drawn
    bool hingeAtEnd = false; ///< hinge at the far edge of the opening
};
DoorSwing parseDoorSwing(const QString &text);

} // namespace AiTwinGeometryChecks

#endif
