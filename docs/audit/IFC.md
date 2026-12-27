# Ifc area: final report

**Test run:** `run_audit.sh Ifc` gives **56 failed, 20 passed, 0 skipped**.
- The 56 failures are 55 defect slots; `exportHasSchemaAttributeCounts` fails for both schemas. The 20 passes include init and cleanup, so 18 are real checks.
- Five full runs failed the same slots. An AddressSanitizer build of the test (library not instrumented) reported nothing.

**Files (only these two are mine; nothing committed, no product code touched):**
- `C:\1_WORK\EngiCore-audit\tests\independent\engines\tst_AuditIfc.cpp`
- `C:\1_WORK\EngiCore-audit\tests\independent\engines\audit_ifc_reference.py` (ifcopenshell volumes, bounds and schema check over fixtures dumped with `AUDIT_IFC_DUMP`)

**Sources of expected values:** hand calculation. I also ran the 64 dumped IFC files through ifcopenshell 0.9; the deliberately damaged files were left out, and slots that reuse one file name leave only their last variant. I compared the volumes and bounds the slots rely on by eye, and they agree. BCF was checked against the official buildingSMART XSDs, attribute counts against ifcopenshell's schema tables.

**Correction made during the work:** my first run had two false results (slab area 0, hip-roof failure) from a dangling reference in my own test. It is fixed. The hip roof is correct in the engine; the slab defect is real, with NetArea 53.76.

## 1. Defects
All are confirmed by running unless marked otherwise. Paths are under `C:\1_WORK\EngiCore-audit\src\core\`. "MI" = `engineering\AiIfcModelIndex.cpp`, "GP" = `engineering\AiIfcGeometryProvider.cpp`, "BE" = `AiBimEngine.cpp`, "SL" = `engineering\AiIfc2dSlicer.cpp`, "B" = `engineering\AiIfcBuilder.cpp`, "CE" = `engineering\AiSpatialClashEngine.cpp`.

### Critical
| ID | Input | Engine | Expected | Code | Slot |
|---|---|---|---|---|---|
| I1 | mm project that also contains a metre unit (map CRS, or an unused one) | **Random scale per process, 1 or 0.001.** Official buildingSMART `IFC4 Building-Hvac.ifc` read 40 times: 11 at 0.001, 29 at 1. IFC4.3 `Building-Architecture`: 22/18. BCF-XML `Architectural.ifc`: 20/20 | 0.001 always | MI:984-1000; same pattern BE:392-414 | `projectUnitIsTakenFromUnitAssignment` |
| I2 | Foot or inch project | Read as metres: 80 instead of 2.2653 m³. BOQ too. Official `column-straight-rectangle-tessellation.ifc` (inch): scale 1 in 40 of 40 | 80 ft³ × 0.3048³ | same | `footAndInch…`, `boqOfFootModel…` |
| I3 | Clash check with a wall whose geometry is unsupported (clipped wall) and a duct through it | 0 clashes, ok=true, nothing reported | 1 clash or a warning | BE:1746-1778, GP:1601-1605 | `clashUnsupportedGeometryIsReported` |
| I4 | Rotated pipe 1.4 m from a column | "Confirmed 3D intersection" | none | CE:213-255 | `clashRotatedPipeBesideColumn…` |
| I5 | Pipe through a wall at 45°, beside an opening | 0 clashes | 1 | opening box in CE | `clashPipeThroughRotatedWall…` |
| I6 | STEP records wrapped over several lines | All geometry dropped, labelled "no_shape_representation". Allplan sample: 75 of 75 elements lost; clash gives 0 | 2.4 m³ | GP:1323 | `entityWrappedOverSeveralLines…` |
| I7 | BOQ, mm project, Length 450 without its own unit | 450 m | 0.45 m | BE:546; similar guess at MI:212-214 (40 mm → 40 m) | `boqShortLength…`, `indexShortLength…` |
| I8 | BOQ, elements and rooms without Qto sets | 0 m³ and 0 m², no warning | 2.4 and 20, or a warning | BE BOQ | `boqWithoutQuantities…` |
| I9 | BOQ with ramp flight, chimney, tank, outlet | 1 of 5 elements counted, silent. Samples: IFC4.3 Rail counts 1 of 75, Road 1 of 35 | 5, or list them | BE:198-223, 581 | `boqReportsElementClasses…` |
| I10 | Plan of a wall at 45° | 19.8 m² of cut wall | 1.8 m² | SL:1611-1639 | `planDrawsRotatedWall…` |
| I11 | Plan dimensions, 100 mm walls | Shows 5966 mm | 6000, 5900 or 5800 | SL:84-110 (averages stations within 65 mm) | `planDimensionsAreNotAveraged` |
| I12 | Section along a wall with a window | 9 m² (whole wall removed at window height) | 16.2 m² | SL:1878-1911 | `sectionAlongWall…` |
| I13 | Plan with an unsupported wall | 1 of 2 walls drawn, ok=true, silent | 2, or a warning | SL:1373-1377, 2201-2215 | `planReportsElements…` |
| I14 | Storey `Elevation` = `$` | Storey z = 0, so the L2 plan shows the L1 wall | z = 3 m | MI:1015 | `storeyElevation…`, `planOfSecondStorey…` |
| I15 | Export of a twin with no fire data | Writes FireRating REI 90 and others (5 values); from code also EI 30, R 60, RE 30 and breaker C32 | absent, or a warning | B:859, 959, 1077, 1098, 1315, 1523, 1693 | `exportDoesNotInventFireRating` |
| I16 | L-shaped plan / L-shaped room export | Slab 53.76 m²; room body 60 m³; no warning | 41.76; 48 | B:1428-1460, 997-1009 | `exportSlabFollows…`, `exportLShapedRoom…` |
| I17 | Diff: wall turned 90°, or lengthened 4 → 6 m without Qto | has_changes=false | changed | `engineering\AiIfcRevisionDiffer.cpp` (compares origin only) | `diffFindsRotation…`, `diffFindsChangedGeometry…` |

### Major
| ID | Finding | Code | Slot |
|---|---|---|---|
| I18 | Wrong net volume labelled **exact**: profile with voids 2.0 (expected 1.28); opening in rotated wall 3.23 (4.86); triangular opening 6.0 (6.6); overlapping openings 4.32 (4.59); downward tilt 2.0 (1.6); mapped scale 1 (8); non-uniform map loses its position; arc 1.5 (1.571) | GP:904-926, 1673-1685, 1062, 1107, 158, 453 | 8 slots |
| I19 | Brep faces with holes: 0.833 (0.75), labelled approximate. IFC2x3 samples: 41 of 41 brep mismatches have inner bounds, worst 9.1 against 0.47 m³ | GP:637-661 | `facetedBrepWithHoleInFace` |
| I20 | Truncated file: ok=true, partial_parse=false, no warning | MI:885-971 | `truncatedFile…` |
| I21 | 200,000 nested placements: SIGSEGV | MI:1136-1188 | `deepPlacementChain…` |
| I22 | Exported records break the schema. IFC4: wall 8 attributes instead of 9, window and door 10 instead of 13, wall opening 8 instead of 9. IFC2X3: quantities 5 instead of 4 (227 in the example house), classification 7 and 6 instead of 4. The example house audit still says `mge_ready: true` | B:849, 909, 939, 1500, 1966-1969 | `exportHasSchemaAttributeCounts` |
| I23 | IFC2X3 export of a mesh node uses `IFCTRIANGULATEDFACESET`, which that schema lacks; ifcopenshell cannot build the shape | B mesh branch | `exportMeshNode…` |
| I24 | Any twin edit changes every GlobalId (0 of 4 walls kept) | B:633, 76-87 | `exportKeepsGlobalIds…` |
| I25 | Clash with overlapping class lists: elements clash with themselves, pairs counted twice (4 instead of 1) | BE:1740-1778 | `clashElementDoesNot…`, `clashPair…` |
| I26 | IfcPump and IfcValve silently left out of the default clash | BE default class sets | `clashMepClasses…` |
| I27 | Diff sees 1 of 3 changes when several property sets share a property name | MI:1265-1278 | `diffSeesEveryPropertySet` |
| I28 | BCF 2.1 and 3.0 fail the official XSDs. 2.1: CreationDate, Visibility. 3.0: also AspectRatio, Viewpoints position, version file; `extensions.xml` is missing | `engineering\AiBcfIssueExporter.cpp`:171, 200 | `bcf21…`, `bcf30…` |
| I29 | Clean model plus a BCF path gives ok=false | same file:383 | `cleanModelWithBcfPath…` |
| I30 | Clearance issue at x = 102: camera at x = 2 | BE:1821-1827 | `bcfCamera…` |
| I31 | Unknown quantity name or broken regex blames the elements (2 false findings, 0 unhandled) | BCF exporter:324, 339 | `requirementRules…` |
| I32 | Gable roof section drawn as a rectangle, 12 m² instead of 6 | SL:1912-1921 | `sectionOfGableRoof…` |
| I33 | Stair NetVolume 13.5 for a 33.75 m³ body; flat roof exported 1.6 m thick; no warnings | B:1081, 1595 | `exportStair…`, `exportFlatRoof…` |
| I34 | Audit reports parts of an assembly as orphans (error) | BE:845 | `auditDoesNotFlag…` |

### Minor
- Slab width reported as length: `boqDoesNotReportWidth…`, BE:531-533.
- Clearance uses the largest axis gap, not the distance: `clashDiagonal…`, CE:258, 278.
- Round column drawn as a square: `planDrawsRoundColumn…`, SL:1717-1727.
- Audit accepts forbidden GlobalId characters and duplicate storey ids: `auditChecks…`, `auditFindsDuplicate…`, BE:834.
- `\S\` text directive not decoded: `shiftedLatin…`, BE:683-748.

**Why I18 is not critical:** nothing under `src` outside the provider reads `netVolumeM3`, so no tool output shows these volumes today; the exposure is through the library API. The opening boxes behind them do cause I5.

**Suspected only (read, not run):**
- Openings narrower than 120 mm or with an unknown host are skipped on export (B:887-902).
- Names containing `%1` may be corrupted by chained `.arg()`.
- Duplicate GlobalIds in a diff: the last one wins (BE:1250-1258).

## 2. Cause and smallest fix
- **I1, I2:** the reader takes the first length unit it meets in a randomly ordered hash. Fix: follow IfcProject → IfcUnitAssignment, resolve IfcConversionBasedUnit, share one function between MI and BE, and refuse or warn if unresolved. Convert areas and volumes too.
- **I3, I13, I8, I9, I26:** skipped data is not counted. Fix: add skipped/unsupported counts by class, plus a warning, to each result.
- **I4, I5:** bounding boxes are presented as confirmation. Fix: call them candidates unless both bodies are axis-aligned boxes, then confirm with meshes. The UI viewer already does this (`docs/GOAL_W4_S6_WORKBENCH_BIM.md:91`).
- **I6:** `.` does not match a newline. Fix: reuse the MI statement parser, which handles wrapping.
- **I7:** units guessed from magnitude. Fix: quantity's own unit, else project unit.
- **I10, I12, I32:** drawn from bounding boxes. Fix: cut `surfaceFaces` with the plane; until then warn for non-axis-aligned elements.
- **I11:** use clustering only to choose stations, never to average them.
- **I14:** fall back to the storey placement when Elevation is `$`.
- **I15:** write only values present in the twin.
- **I16:** use the wall outline and `polygon_mm`, or warn.
- **I17:** compare the full placement matrix and a geometry fingerprint.
- **I18:** subtract openings in the host's local axes by real profile; apply inner curves, map scale and |z|; otherwise do not label the result exact.
- **I19:** include inner bounds as holes.
- **I20:** require ENDSEC. **I21:** resolve placements iteratively or cap the depth.
- **I22, I23:** pad attributes per schema; use a faceted brep for IFC2X3.
- **I24:** seed ids from project code plus element id.
- **I25:** skip identical ids and normalise pairs. **I27:** key properties by set and name.
- **I28–I31:** add the required elements; treat zero topics as success; use element centres when there is no clash region; return unusable rules as unhandled.
- **I33:** compute from the exported body, or warn. **I34:** inherit the storey through IfcRelAggregates.

## 3. Checked and correct
**18 passing slots:** mm/cm/m units, nested and rotated placements, upward tilt, straight opening, tessellated cube, unsupported geometry reported at provider level, malformed files (5 variants, no crash), Cyrillic round trip, metric BOQ sums, systems, basic clash cases (penetration, touch, containment, clearance, apart), diff of a move and of renumbering, plain plan and cross section, exported wall quantities, hip roof, MEP pipe and system, GlobalId validity and uniqueness.

**Public files:** 38 (35 buildingSMART samples, 3 from BCF-XML), 1779 elements compared in one pass. No crash or timeout.
- 1312 matched (volume within 1 %, bounds within 2 cm).
- 334 had the wrong scale (I1, I2). This number varies by run because of I1.
- 75 lost their geometry (I6).
- 12 were honestly marked unsupported.
- 44 differed in volume only: 41 from I19, 1 from a U-shaped opening (I18), and 2 readings of one chimney mesh that is an open shell with no defined volume, so not counted.
- 2 were a wrong reference: the file is in mm and the engine is right.

**Example house export, both schemas:** 422 GlobalIds, all unique; 45 of 53 quantities match the body.

**Not checked:**
- IFC2X3 as reader input beyond the samples.
- Hidden-line quality, facades, and the written DWG files.
- Federated two-file clash.
- MEP ports (from code, the builder does not export them).
- Large models over 12 MB.
- Third-party BCF viewers.

## 4. Questions
1. Room NetVolume uses the twin's stated `area_m2`, not the body; 7 of 12 example rooms differ, the largest 24.07 against 30.79 m³. Intended?
2. `docs/summaries/10_ENG_ENG01_ENG11.md:36` documents limited support for curved B-Rep and clipping. I therefore did not count the lack of support itself, only the silence in tool results (I3, I13). Agreed?

**Suggested order:** I1 and I2 first (they corrupt clash, slices and BOQ for ordinary files), then I6, then the silent omissions I3, I8, I9 and I13.
