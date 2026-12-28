# Audit "Step": AiStepExchange and AiParametric3dEngine

**Bottom line**
- **STEP reading is not usable for files from real CAD systems.** A plain box written by OpenCascade reads as ok=true, volume 0, mass 0, no warning. In all 34 usable OpenCascade files the volume was wrong.
- **STEP export cannot be opened by OpenCascade.** It finds 0 solids, even for a box.
- **The parametric engine is accurate for simple boolean bodies.** It gives silently wrong volumes with about 20 or more holes, with spheres that cross a surface, and with several modifiers.

Files written (nothing committed, product code untouched):
- `C:\1_WORK\EngiCore-audit\tests\independent\engines\tst_AuditStep.cpp`
- `C:\1_WORK\EngiCore-audit\tests\independent\engines\audit_step_occ.py` (OpenCascade check of the test's fixtures and of engine exports)

## 1. Defects
All are confirmed by running. In the code column, S = `AiStepExchange.cpp` and P = `AiParametric3dEngine.cpp`, both in `src/core/engineering`. Slot names have the prefix `defect_`. "OCC" means OpenCascade 8.0 read the same fixture as a valid solid with the expected volume.

### Critical

| ID | Input | Engine (ok=true) | Expected, source | Code | Slot |
|---|---|---|---|---|---|
| S1 | Box 100x60x10 with some faces `same_sense=.F.`, as OCC writes any box | V=0, mass 0 | 60000 mm³, OCC | S:871 | readerFlipsFacesWithSameSenseFalse |
| S2 | Assembly with 3 instances (shifted, rotated) | 1 plate at origin, V=60000 | 180000, bbox 600x300x60, OCC | S:761, 960 | readerIgnoresAssemblyPlacementsAndRepeatedInstances |
| S3 | Plate with rectangular window | 54667 | 52000, OCC | S:852 | readerFillsWindowsInPlanarFaces |
| S4 | Plate with round hole d40 | 60000, no warning | 47433.6, OCC | S:852, 870 | readerDropsRoundHoleWithoutWarning |
| S5 | L-shaped (concave) faces | area 17600 | 11200, V=36000, OCC | S:876 | readerTriangulatesConcaveFacesAsFan |
| S6 | Assembly of plate + cylinder | cylinder missing, no warning | 2 parts, or a warning | S:870, 1005 | readerDropsCylindricalPartWithoutWarning |
| S7 | Assembly of plate + box with closed cavity (`BREP_WITH_VOIDS`) | cavity part missing, no warning | 116000, OCC | S:~893 | readerDropsSolidsWithVoidsWithoutWarning |
| S8 | File in feet | 1 ft reads as 1 mm | 304.8 mm | S:~578-598 | readerTreatsFeetAsMillimetres |
| S9 | Inch file whose SI unit entity comes first | 1 in reads as 1 mm | 25.4 mm, OCC | S:~578-598 | readerTakesInchFileAsMillimetresWhenSiUnitComesFirst |
| S10 | Truncated file | first part only, no warning | error or warning | S:539 | readerAcceptsTruncatedFileWithoutWarning |
| S11 | Repeated `SHAPE_REPRESENTATION_RELATIONSHIP` of a representation to itself | each line doubles the volume; 24 lines run over 40 s; 40 lines abort with `bad_alloc` under a 3 GB limit | 1 solid | S:784 | readerDoublesGeometryOnRepeatedRepresentationRelationships |
| S12 | Any STEP export | OCC: "Face is not of FaceSurface Type", 0 solids | 1 valid solid of 60000 | S:409 | exportedFacesHaveNoSurfaceAndCannotBeOpened |
| P1 | Plate with 5x5 holes | 77695 (-11 %). 10x10 holes: -44 %, height 66 mm instead of 10, 23 s | 87576.7, inscribed 24-gon area | P:1291, 1613 | manyHolesGiveWrongVolume |
| P2 | Cube minus a half-sunk default sphere | 1 000 311, so subtracting adds volume. Union +2.4 %, intersect +10.7 % | 967 958, volume of the engine's own polyhedron | P:1290, 1640 | subtractingSphereIncreasesVolume |
| P3 | Blind hole on the lower step of a part | hole not cut | 118447, formula | P:1858 | blindHoleOnLowerStepIsSilentlySkipped |
| P4 | `shell` on an L-shaped part | 24984 (-32 %) | 36992, by hand | P:~1945-1985 | shellOfConcavePartHasWrongWalls |
| P5 | `revolve` 90° of a ring profile | 3538 (closed profile), 4428 (open profile) | 6871.5, formula | P:894, 915 | partialRingRevolveHasWrongVolume |
| P6 | `material` set on the base of a boolean (`shell` and array sources behave the same) | St3 steel, 7.787 kg | aluminium, 2.678 kg | P:2068, 1687, 2596 | materialOfBooleanBaseIsReplacedBySteel |
| M1 | Mates listed top-down (Top on Mid, then Mid on Base) | 10 mm overlap, first mate broken | both mates hold | P:2797 | laterMateBreaksEarlierOne |
| M2 | Contradictory mate cycle | ok=true | refusal | P:2797 | cyclicContradictoryMatesAreAccepted |
| M3 | `coaxial` on a lever with an off-centre hub | pin at X=40 | X=0 | P:2720 | coaxialUsesBoundingBoxCentreInsteadOfAxis |

### Major

| ID | Input | Engine (ok=true) | Expected | Code | Slot |
|---|---|---|---|---|---|
| S13 | STEP without a material | "St3, resolved from catalogue", with a mass | marked as an assumption | S:954 | readerInventsSteelForFilesWithoutMaterial |
| P7 | Full `revolve` of an unclosed profile | 51030 (+86 %) | 27488.9 or refusal | P:894 | revolveOfUnclosedProfileReportsVolumeOfOpenMesh |
| P8 | Box 200x20x30, chamfer 2 | end face 19.6 mm wide | 16 mm; volume from OCC MakeChamfer | P:159 | boxChamferIsNotUniform |
| P9 | Loft of two 100x2 rectangles | 1870 (-6.5 %) | 2000 | P:471 | loftOfRectanglesCutsCorners |
| P10 | Hole `axis:"axis_x"` (the spelling mates use) | drilled along Z | along X, or refusal | P:1787 | unknownHoleAxisFallsBackToZ |
| P11 | Hole outside the part | nothing cut, no message | refusal or warning | P:1858 | holeMissingThePartIsNotReported |
| P12 | Overlapping linear array | 5000 | 3000 | P:2125 | overlappingArrayCountsMaterialTwice |
| P13 | Array `count` 200; `revolve` 2° | 128 copies; 5° | as asked, or refusal | P:2108, 867 | arrayCountAndAngleAreClampedSilently |
| P14 | Default cylinder and sphere | -0.64 % and -2.09 % | within 0.5 % (the project's own S3-04 target), or a declared tolerance | P:705, 814 | defaultFacetingErrorIsNotDeclared |
| P15 | Plate with 3x2 holes | volume right, mesh not closed | "watertight", per tool description | P:1382 | sixHolePlateIsNotWatertight |
| M4 | `coaxial` of perpendicular cylinders | reported as applied | refusal or alignment | P:2720 | coaxialOfPerpendicularCylindersIsReportedAsApplied |
| M5 | Mate to a duplicated part name | last part taken silently | refusal | P:2623 | mateToDuplicatedPartNamePicksOneSilently |

### Minor

| ID | Defect | Code | Slot |
|---|---|---|---|
| S14 | Predefined colours such as 'red' are lost (OCC writes these for pure colours) | S:644 | readerLosesPredefinedColours |
| S15 | Line break kept inside wrapped names | S:101 | readerKeepsLineBreakInsideNames |
| S16 | Unit entity not in alphabetical order; OCC reports a check message | S:361 | exportedComplexUnitIsNotAlphabetical |
| P16 | STL keeps 7 digits: 10.5 mm becomes 10 mm at X = 12 km | P:2991 | stlLosesDimensionsFarFromOrigin |

## 2. Causes and smallest fixes
**Reader**
- **S1:** the loop is reversed when `same_sense` differs from the bound flag. Reverse only when the bound flag is `.F.`.
- **S3, S4, S5:** only the outer loop is used, as a triangle fan. Project to the face plane, bridge the holes and ear-clip; concave ear-clipping already exists in P.
- **S2:** occurrences are only counted. Walk the assembly tree, multiply the `ITEM_DEFINED_TRANSFORMATION` matrices, emit one part per occurrence and guard against cycles.
- **S4, S6, S7:** the only warning fires when no part at all was read. Count every skipped face, solid and product and always warn. Then add circular edges and cylinder/cone/sphere/torus surfaces, and `BREP_WITH_VOIDS`.
- **S8, S9:** resolve the unit through `GLOBAL_UNIT_ASSIGNED_CONTEXT` and the numeric conversion factor. Refuse unknown units.
- **S10:** require `ENDSEC` and `END-ISO-10303-21`, and warn about unresolved references.
- **S11:** store representation links as a set and traverse with a visited list.
- **S13:** mark the material as assumed.

**Until the reader is fixed, the safest patch is to refuse, or warn loudly, whenever anything was skipped or the resulting mesh is not closed.**

**Export (S12):** write `FACE_SURFACE` with a `PLANE` instead of `FACE`. I tested this by patching exported files: OCC then read the box and a 2-part assembly as valid, with the right volumes, positions and names, and two colours present (values not compared). The rule comes from the AP214 schema page on steptools.com, seen as a search summary rather than the ISO text.

**Booleans and modifiers**
- **P1:** `clipPolygons` appears to drop the remaining polygons once 60000 is exceeded. **P2:** nodes deeper than 160 appear to be left unsplit. I inferred both from the code and from where errors begin; I did not rebuild to prove it. Minimum fix: return an error at either limit. Better: merge coplanar pieces between cuts and choose split planes so the tree stays shallow.
- **P3, P11:** measure depth from `position`, and refuse if the volume did not change.
- **P4:** offset the faces properly, or refuse non-convex parts.
- **P5, P7:** drop the duplicate closing point, and close the profile automatically.
- **P6:** carry `materialSpec` and density through `csgPolysToMesh`, `shell` and arrays.
- **P8:** offset edges by distance instead of scaling about the centre.
- **P9:** keep the original corners when resampling.
- **P10, P13, M5:** refuse invalid or ambiguous input.
- **P12:** union the instances or warn.
- **P14:** report the tolerance, or compute primitives analytically.
- **P15:** the seam repair stops above 8000 triangles; `is_manifold=false` also appears on correct parts, so it is no use as a warning today.

**Mates**
- **M1, M2:** after solving, re-check every mate and refuse if any is violated. A dependency sort then fixes the order.
- **M3, M4:** use real cylinder axes, or refuse when there are none.

## 3. Checked and correct
- **300 random booleans against OCC** (boxes and prisms, half of them rotated, 1 to 3 tools): volume and centre of mass agree in all 225 non-empty cases, and both sides agree on the 75 empty ones. Ten tiny bodies differ only through 2-decimal rounding of inertia.
- **Hand-calculated booleans:** coplanar, touching, contained, equal and disjoint operands. Impossible results are refused.
- **Hole patterns:** up to 16 holes in a plate, and a flange with 16 bolt holes plus a bore, have the right volume. The next sizes tried (20 holes; 20 plus a bore) are wrong.
- **Primitives:** polygonal volumes, extrude along X/Y/Z, mirror, negative scale and outward orientation. Sizes from 0.01 mm to 10 km.
- **Mass properties:** mass, centre, inertia tensor, principal moments and the parallel-axis theorem.
- **Simple mates:** distance sign on opposite faces, direct conflicts, unknown parts, non-parallel faces, and refusal of `angle`.
- **STEP:** simple planar solids with outward planes, Cyrillic names, RGB colours, mm/cm/m/µm and OCC-ordered inch files (by bbox). The engine reads back its own export. Empty and non-STEP input is refused. A 30 MB file with 193 000 triangles imports in 1.9 s.
- **Fixtures:** 15 of 15 checked STEP fixtures were confirmed as valid solids by OCC with the expected volumes.

**Not checked**
- The `inspect_step_iges` tool end to end. The MCP server refuses it in its read-only mode; I read the wrapper code only, and it passes these numbers through with ok=true.
- STEP conversions to IFC, DWG and PNG. They use the same imported mesh.
- AP242 tessellated geometry, `MAPPED_ITEM` instances and mixed units in one file.
- Files saved by commercial CAD systems; none were available.

**Questions for you**
1. An unknown material name gets 7850 kg/m³; the only marker is `resolved_from_catalog:false`. Is that enough when the mass goes into the title block?
2. Should `inspect` of a STEP file be blocked in read-only MCP mode, when the native reader starts no external process?
3. Should a file containing only curved solids return ok=true with volume 0 and a warning, as it does now?

## 4. Final test run
`run_audit.sh Step`: **31 passed, 39 failed, 0 skipped**, 2.6 s. There are 37 defect slots and all of them fail; two have two data rows each, hence 39. The 31 passes are 29 correct-behaviour rows plus QTest's own init and cleanup.
