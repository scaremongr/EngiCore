AUDIT REPORT: Calc (calculation engines)

Test file: C:\1_WORK\EngiCore-audit\tests\independent\engines\tst_AuditCalc.cpp (the only repo file I added; no product code changed, nothing committed).
Run: `run_audit.sh Calc` in WSL.

Result: 150 passed, 83 failed, 0 skipped (0.6 s). There are 51 defect slots (83 data rows) and all 51 fail, every row. The 22 `correct_*` slots (148 rows) all pass; the other 2 passes are QtTest init/cleanup.

Paths below are relative to C:\1_WORK\EngiCore-audit\src\core. All table rows were reproduced by running unless marked otherwise. "Silent" means ok=true with no warning.

Short names: Reg = engineering/AiCalcRegistry.cpp, Solver = engineering/AiEngineeringSolver.cpp, Tools = AiEngineeringTools.cpp, Mat = engineering/AiMaterialCatalog.cpp.

## 1. Defects

### Critical (process crash or silently wrong result)

| ID | Input | Engine | Expected (source) | Where | Slot |
|---|---|---|---|---|---|
| C1 | Notebook script with top-level `return x`, `break` or `continue` | The whole process aborts; seen through MCP too, the next request is dead | {ok:false,error}, as the header promises | Solver 1671-1676, 2231-2251 | defect_scriptMustNotAbortTheProcess |
| C2 | A sum of 30,000 terms, or 100,000 nested parentheses (5,000 parentheses are fine) | Segfault | Refusal | Solver, recursive parser/evaluator | defect_longExpressionMustNotOverflowTheStack |
| C3 | "380 В" as U_v; "0,6" as cos_phi; "1ph" as phases | Input dropped, default used: 76.41 A; 76.41 A; 0.46 % | 80.44 A; 108.25 A; 2.78 % (hand, I=P/(√3·U·cosφ)), or refusal | Reg 29-54 | defect_unreadableStringFallsBackToDefault |
| C4 | Unknown names: `cosphi`; `door_area_m2`/`ceiling_area_m2`; a window given beside envelope_items | Ignored: 76.41 A; 250 W; 250 W | 129.9 A; 1150 W; 750 W (Q=A/R·ΔT), or a warning | Reg, all procedures | defect_unknownInputNameIsIgnored |
| C5 | Contradictory pairs: L_m=5 with L_mm=50000; D_mm=50 with D_m=0.1; Q_m3h=1000 with Q_m3s=1; strip load with pad load | One value silently dropped | contradictory_inputs, which the registry already uses for I_a/P_kw | Reg 70-118, 1943, 2553 | defect_contradictoryInputsAreNotReported |
| C6 | mcb_a "C25" on 2.5 mm² Cu | Replaced by an automatic rating, coordination OK. The number 25 is correctly flagged | Refuse or parse. By separate probe, "C16" in the short-circuit procedure also silently skips the trip check | Reg 1042-1449, 1451-1642 | defect_breakerRatingGivenAsTextDisablesTheCheck |
| C7 | 6 groups × 100 kW, cosφ 0.9 | Main breaker 400 A | Ib = 962 A, needs Ib ≤ In (IEC 60364-4-43, 433.1) | Reg 1141-1150 | defect_mainBreakerBelowDesignCurrent |
| C8 | One 10 kW single-phase group | Main breaker 16 A | Phase current 43.5 A | Reg 1358-1364 | defect_mainBreakerForSinglePhaseLoad |
| C9 | Short circuit: profile nec_us_480; or U_line_v=690 | Ik1 = 2507 A; 4806 A | 5790 A; 8324 A (U0 = U_line/√3) | Reg 1476 | defect_phaseVoltageDoesNotMatchLineVoltage |
| C10 | Steel I-beam table, W cm³ / I cm⁴: 12Б1 51.3/308; 14Б1 72.1/505; 16Б1 98.7/789; 18Б1 131/1180; 25Б1 307/3840; 30Б1 464/6950 | Properties overstated by 8-20 % | 43.8/257; 63.3/435; 87.8/689; 120.1/1063; 285.3/3537; 427/6328 (ГОСТ 26020-83; 25Б1 from a published ГОСТ 35087-2024 listing, consistent with its geometry) | Reg 2316-2324 | defect_steelBeamCatalogueOverstatesSections |
| C11 | Beam L=6 m, q=15.4 kN/m, deflection limit L/100 | 25Б1, utilisation 0.99 | Real utilisation 1.065, fails (M=69.3 kNm, W=285.3) | same table | defect_beamPassesWithRealUtilisationAboveOne |
| C12 | Beam with ry_mpa=200 | Shear utilisation 0.575 | 0.690 (Rs=0.58·Ry, СП 16) | Reg 2235-2239 | defect_shearStrengthIgnoresGivenSteelStrength |
| C13 | MEP pipe rising 30 m in plan and 40 m in height; 10 m run plus 30 m riser | 30 m; 10 m (riser lost) | 50 m; 40 m | engineering/AiMepGraphExtractor.cpp 84-87 | defect_verticalPipeLengthIsLost |
| C14 | Pipe ends 3 m apart in height, same plan point | Joined into one network | 2 networks | same file | defect_pipesAtDifferentElevationsAreJoined |
| C15 | Verifier: drop 9.47 % against a 5 % limit | verdict pass, no reason given | Must surface the limit; the calculation itself did warn | engineering/AiMepGraphCalcVerifier.cpp 96-209 | defect_verifierPassesBranchAboveDropLimit |
| C16 | Verifier: reference 9.47 **V**, computed 9.47 **%** | pass | Unit mismatch (real drop is 37.9 V) | same file, 117 | defect_verifierComparesPercentWithVolts |
| C17 | Simple formula mode, material "aluminum" | Copper used, 6.44 V | 10.38 V | Tools 1691 | defect_formulaTreatsAluminumAsCopper |
| C18 | `pi*(D^2-d^2)/4`, D=100, d=80 | 0 | 2827.43 | Tools 1357-1366 | defect_formulaMixesParametersThatDifferInCase |
| C19 | Convert 5 mW→W, 5 mPa→Pa, 5 мВт→Вт; 5 Mg→kg | 5·10⁶; 5·10⁻⁶ | 0.005; 5000 (SI prefixes are case sensitive) | intl/AiUnitCatalog.cpp 165-177 | defect_convertIgnoresPrefixCase |
| C20 | table_sum: qty "10 шт"; price "1,234.50"; vat_rate "20%" | 100; 10; 100 | 1000; 1244.50; 120 | Tools 1500-1619 | defect_tableSumGuessesUnreadableCells |
| C21 | solve_root on 1/(x-0.3), and on tan over [1,2] | The pole is returned as a root | No root exists | Solver 1508 | defect_poleIsReportedAsRoot |
| C22 | solve_root: exp(-x); 1/x; x²-4 on [3,5] | 23.1; 1.26·10¹⁰; 2 | No root in the interval | Solver 1480-1499 | defect_rootOutsideIntervalOrMissingIsReported |
| C23 | solve_root on b⁴/12 = 0.005⁴/12 | 0.001 (interval end) | 0.005 | Solver 1477 | defect_rootAbsoluteToleranceReturnsIntervalEnd |
| C24 | solve_linear on an unsupported two-bar stiffness matrix | u = 6.7·10¹⁰ m | Singular (K·1=0) | Solver 1400 | defect_mechanismStiffnessMatrixIsSolved |
| C25 | `M = x F` (5, 2); a sum continued on lines starting with "+" | 5; 1 | 10; 6, or a syntax error | Solver 726-735 | defect_missingOperatorIsSilentlyDropped, defect_continuationLineIsSilentlyDropped |
| C26 | `1_500` | 500 | 1500 or refusal | Solver 234-243 | defect_digitGroupingIsReadAsUnitFactor |
| C27 | ceil(12.3_mm) | 1000 mm | 13 mm | Solver 1875-1883 | defect_roundingWorksInMetresNotInDisplayedUnit |
| C28 | Input {"value":"12,5","unit":"mm"} | 0 | 12.5 or refusal | Solver 1319 | defect_unreadableInputValueBecomesZero |
| C29 | assert([1,2]==[3,4]); assert(1_mm4==0_mm4) | Both pass | Both must fail | Solver 1685-1699 | defect_differentListsCompareEqual, defect_smallSiQuantitiesCompareEqual |
| C30 | Материал "Оргстекло"; "Стекловата"; "Керамзитобетон"; "Газобетон D400"/"D600" | 2500; 2500; 2450; 500/500 kg/m³ | ~1190; ≤~200; 500-2000; 400/600 | Mat 289-304, 169-172 | defect_materialNameMatchesWrongDensity |
| C31 | Material "Дуб", 0.1 m³ | 785 kg, labelled "Дуб" | ~70 kg. The only hint is a resolved_from_catalog=false flag | Mat 307-314 | defect_unknownMaterialGetsSteelMass |

### Major

| ID | Input | Engine | Expected | Where | Slot |
|---|---|---|---|---|---|
| M1 | Convert or expression with small results: 2.5 mm²→m²; 0.4 mm²→m²; 0.05·0.1³/12 | 3e-6; 0; 4e-6 (convert's `raw_value` is right) | 2.5e-6; 4e-7; 4.167e-6 | Tools 1430, 1491 | defect_defaultRoundingDestroysSmallValues |
| M2 | acos(1.2); 1e308*100; max([5,acos(2)]) | ok=true with null, null, 5 | Error | Solver 1907-1916 and result output | defect_nonFiniteResultIsOk |
| M3 | to(20_degC,'K') | 20 K | 293.15 K or refusal | Solver 160 | defect_celsiusConvertsToKelvinWithoutOffset |
| M4 | norm([3_mm,4_mm]); dot([2_kN],[3_m]) | 0.005 and 6000, no unit | Units kept | Solver, vector functions | defect_vectorFunctionsDropDimensions |
| M5 | [100_mm, 100_mm+0_mm] | [100, 0.1], unlabelled | Same unit for both | Solver 453-457 | defect_listElementsHaveMixedUnitsWithoutLabels |
| M6 | log(100) | 2 in expression mode, 4.605 in notebook mode | One meaning | Tools 380, Solver 1856 | defect_logMeansDifferentThingsInTwoModes |
| M7 | 220 kW with auto_upgrade | Text says 240 mm² (Iz=370) was chosen "для выполнения Ib ≤ In(400) ≤ Iz" | 400 > 370; the coordination flag itself is false | Reg 1307 | defect_autoUpgradeClaimsCoordinationThatFails |
| M8 | Profile gost_32144_2013 (the default) | 400/230 V | ГОСТ 32144-2013, 4.2.2: 380/220 V. Currents come out 5 % lower. Same load gives 80.44 A in formula mode and 76.41 A in the registry | Reg 351-361, Tools 1633 | defect_gost32144ProfileUses400V |
| M9 | Copper pipe DN25 | Bore 27.1 mm (steel ГОСТ 3262) | 25.0-26.2 mm (EN 1057, unverified reference) | Reg 1784 | defect_copperPipeUsesSteelDiameters |
| M10 | Rafter gamma_f=-1 | ok, utilisation -0.893 | Refusal, as for beams | Reg 2455-2460 | defect_rafterAcceptsImpossibleLoadFactor |
| M11 | Formula mode eta=92 | 0.87 A | Refusal, as in the registry | Tools 1648 | defect_formulaAcceptsEfficiencyAboveOne |

### Minor

| ID | Finding | Where | Slot |
|---|---|---|---|
| m1 | Default cylinder is a 32-sided prism: D100×1000 steel gives 61.26 kg, exact is 61.65 (-0.64 %) | engineering/AiParametric3dEngine.cpp 705 | defect_cylinderMassIsThatOfAPolygonPrism |
| m2 | "density": 7.85 is taken as kg/m³, so 1 dm³ weighs 0.00785 kg | Mat 344 | defect_densityInGramsPerCm3IsTakenAsKgPerM3 |
| m3 | A 0.4 g part prints mass "0" in the title block | Mat 389-421 | defect_smallMassPrintsAsZero |
| m4 | Water above 120 °C keeps the 120 °C density: 943 instead of 917 kg/m³ at 150 °C (IAPWS) | Reg 1680-1702 | defect_waterDensityIsClampedAbove120C |
| m5 | An assumed S_pe is recorded as source "manual", provided=true. By reading, line 1601 also always marks temp_c as "assumption" | Reg 1600-1601 | defect_assumedPeSectionIsReportedAsManual |
| m6 | P_kw=1e308 gives ok=true with an infinite current | Reg | defect_infiniteResultIsOk |
| m7 | a[1.5] returns an element | Solver | defect_fractionalIndexIsRounded |

Probed, but without a slot:
- `50_kcal` uses 4184 J/kcal while the unit catalogue uses 4186.8.
- t_return below room temperature is accepted.
- Repeated list or string doubling runs for 8 s and exhausts memory despite the 2 s limit.
- A well-conditioned diag(1e-15) matrix is refused as singular.

### Suspected, read only
C:\1_WORK\EngiCore-audit\dwg_core\Builder\Macros\SchematicGenerator.cs, about lines 686-722 (the known "×" defect is excluded):
- Composite sections such as "2х(4х95)" look misparsed.
- Aluminium is recognised only for АВВГ/АпВ, so АсВВГ and СИП get copper resistivity.
- Aluminium resistivity is 0.0285 here and 0.0282 in the registry.
- A missing length (25 m) or power (2 kW) is printed as if it were real data.

## 2. Causes and smallest fixes

- **C1:** Return/Break/Continue signals are not std::exception. Catch them in evaluateScript and return an error with the line.
- **C2:** Recursion has no limit. Add a depth counter in the parser and evaluator.
- **C3, C6, C28, C20:** One root cause: "present but unreadable" is treated as "absent". Make the readers three-state and fail with the field name. This is the most valuable single fix.
- **C4:** Compare input keys with the procedure's declared keys and warn on unknown ones.
- **C5:** When two aliases of one quantity are present and differ, return contradictory_inputs.
- **C7, M7:** pickMcbRating returns 400 when nothing fits. Return "none" with a warning, add larger ratings (315, 630 and up), and reword the message when coordination still fails.
- **C8:** The panel current assumes balanced phases. Size by the most loaded phase, or at least by the largest single-phase current.
- **C9:** U_phase comes from the profile independently of U_line. Derive U_line/√3 when only the line voltage is given, and set 277 V in nec_us_480.
- **C10, C11:** Replace the table with values from one named standard and state that standard in the output.
- **C12:** Compute Rs after reading ry_mpa.
- **C13, C14:** Lengths and node matching use x,y only. Include z.
- **C15, C16:** Copy calculation warnings into the entry reasons and do not pass on a limit breach. Require the reference unit to match or convert.
- **C17:** Use the registry's material parser and refuse unknown words.
- **C18, C19:** Match case exactly first; fall back to case-insensitive only when unambiguous.
- **C21-C23:** Check |f| at the result, drop the secant fallback or restrict it to the interval, and scale the tolerance to the function values.
- **C24:** Use a pivot threshold relative to the matrix norm.
- **C25, C26:** Require a newline or ";" between statements; reject purely numeric unit tokens.
- **C27:** Refuse rounding of a dimensional value without a unit argument, or round in the displayed unit.
- **C29:** Compare lists element by element; use a relative tolerance.
- **C30, C31:** Match whole words and prefer grade numbers. For an unknown material, refuse or add a visible warning.
- **M1:** Round to significant digits. **M2:** Reject non-finite outputs centrally. **M3:** Refuse degC→K in `to`, or apply the offset. **M4, M5:** Carry dimensions through vector functions and print lists in one unit. **M6:** Give `log` one meaning. **M8:** Rename the profile (400/230 V is ГОСТ 29322) or change its voltages. **M9:** Add a copper table. **M10, M11:** Apply the range checks that already exist elsewhere.

## 3. Checked and correct (148 rows)

- **Notebook:** 21 expressions (precedence, powers, trigonometry, matrices), 17 unit cases, 20 refusals, 5 solver problems (3×3 system, cubic, cos x = x, Colebrook, two-span beam).
- **Unit catalogue:** 22 conversions, including Гкал/ч, °C/°F, psi and tons of refrigeration.
- **Electrical:** 3- and 1-phase current; voltage drop with reactance and temperature, Cu and Al; cable/breaker coordination on a small panel; Ik1/Ik3 behind a 400 kVA transformer.
- **Hydraulics and air:** Altshul within 5 % of Colebrook; laminar flow equals Poiseuille; heating flow; pipe selection respects its limits over a flow sweep; round and rectangular ducts (Huebscher).
- **Heat loss:** transmission, infiltration, radiator sections.
- **Structures:** M and Q for 6 support schemes; required W and I; rafter moment and snow factor; strip and pad footings.
- **Refusals:** 20 bad registry inputs.
- **Simple formulas and mass:** pipe weight, heat power, VAT, 18 densities, box inertia, Steiner on a two-part assembly.
- **MEP:** planar graph length; a wrong reference value is failed.

Not checked:
- I-beams 10Б1, 23Б1 and 35Б1-60Б1. 20Б1 matches the СТО АСЧМ value but not ГОСТ 26020, so the table seems to mix standards.
- The bodies of СП 16/64/22, taken from knowledge rather than re-read. The EN 1057, ГОСТ 17622, 25820, 31360 and 10499 figures are also from memory.
- NEC ampacity tables, CSG solids and mates, and the C# calculations by execution.

## 4. Questions for the owner

1. The default conductor temperature is 20 °C, which is optimistic for the breaker trip check. For 80 m of 2.5 mm² Cu with C16, Ik1 is 192 A at 20 °C (trips) and 161 A at 70 °C (does not reach 176 A). The engine is right at both temperatures; should the default be hot? The same applies to voltage drop.
2. When no source data is given, a 15+j25 mΩ impedance is assumed and shown only in details. Should that be a warning?
3. Y/Yn transformer zero-sequence impedance is not considered. Is that intended?
4. `local_loss_factor` is an additive share for pipes (0.30) but a multiplier for ducts (1.3). Unify?
5. `100_mm^2` means (100 mm)², i.e. 10000 mm². Should this be documented?
