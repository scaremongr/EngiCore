# Excel engine audit: result

Test file: `C:\1_WORK\EngiCore-audit\tests\independent\engines\tst_AuditExcel.cpp`. It is the only repository file I created. Product code is untouched, nothing is committed, and none of my processes are still running.

**Final run** (`run_audit.sh Excel`, 13.3 s): 72 QTest entries, 11 passed, 61 failed.
- All 61 `defect_*` slots fail, one assertion each. QTest stops at the first failed check, so later checks in the same slot did not run there. Unless noted, those were confirmed earlier with a probe program.
- All 9 `ok_*` slots pass. The other 2 passes are initTestCase and cleanupTestCase.

**Overall picture:** the engine is unreliable where it returns ok=true or "evaluated" with no warning. The worst areas are `merge_excel_specs`, spec extraction (every openpyxl file is skipped), shared formulas on edit, and type/rounding rules in the evaluator.

File abbreviations (under `C:\1_WORK\EngiCore-audit\src\core\`): Eval = `documents\AiExcelFormulaEvaluator.cpp`, Model = `documents\AiExcelWorkbookModel.cpp`, Pro = `AiExcelProEngine.cpp`.
Sources: MS = Microsoft function documentation, ECMA = ECMA-376 Part 1, hand = manual calculation. I fetched the MS pages for SUBTOTAL, SUMIF and operator precedence. For the comparison, SUM, FLOOR, LEFT and part of the TEXT cases, the independent Python package `formulas` gives the same expected values. Other MS references are from my knowledge of the documentation and were not re-fetched.

## 1. Defects (all confirmed by running)

### Critical: data loss or corruption when editing or building
| id | Input | Engine | Expected (source) | Where | Slot (`defect_` + name) |
|---|---|---|---|---|---|
| X1 | Edit the first cell of a shared formula B1:B4 (`edit_excel_document`, targeted edit) | Formulas B2:B4 lost, ok=true; total becomes 5 in `edit_excel_document` | `=A2*10` etc. kept, total 95 (hand) | Eval 2789-2792, Pro 2198-2214 | editingSharedFormulaMasterKeepsOthers, recalculateToolKeepsSharedFormulas |
| X2 | Shared formula `'KM1'!B1*2` filled down | `'KM2'!B2*2`; a value is read from another sheet, and row insertion writes the wrong formula to the file | `'KM1'!B2*2` (hand) | Model 129-184 | sharedFormulaKeepsQuotedSheetName |
| X3 | Shared `SUM(Data!B:B)` filled right, then row insert | `B:B` written in both columns | `C:C` (hand) | Model 129-184 | sharedWholeColumnFormulaMovesWithColumn |
| X4 | `edit_cells` / `insert_rows` with value "150". The tool schema only allows strings | Stored as text; SUM = 40 | 190 (hand) | Pro 2235-2247; `AiAgentToolSchemas.cpp` 62, ~417 | numericStringEditStaysNumber |
| X5 | Targeted edit of a file with prefixed XML (`x:c`) | `<v>` written without namespace, value lost, ok=true | Value in the spreadsheet namespace (ECMA) | Eval 2796, 2396, 2418 | editKeepsNamespaceOfPrefixedFiles |
| X6 | build: "1.1" and "1.10" | Both become the number 1.1 | Two different positions | Pro 1583-1594 | buildKeepsPositionNumbers |
| X7 | build: "40702810900000000001", "12E3" | 4.07028109e+19, 12000 | Text kept | Pro 1583-1594 | buildKeepsCodes |
| X8 | build: "nan"/"inf", or a control character in text | `<v>nan</v>` or invalid XML, ok=true. openpyxl cannot open the "inf" file | Readable file | Pro 1583-1594, xmlEscape | buildWritesReadableFile |
| X9 | build: JSON `true` | Empty cell, no warning | A value or a warning | Pro, build cell writer | buildKeepsBooleans |

### Critical: `merge_excel_specs` (Pro 1868-2084), always ok=true with no warnings
| id | Input | Engine | Expected | Line | Slot (`defect_merge` + name) |
|---|---|---|---|---|---|
| M1 | Second sheet with data | Only the first sheet is read | All sheets, or a warning | 1914 | ReadsAllSheets |
| M2 | "12,5", "1 250" stored as text | 0 | 12.5, 1250 | 1980 | KeepsTextQuantities |
| M3 | Quantity is a formula without cache (`=50+50`) | 0 | 100 or a warning | 1980 | KeepsUncalculatedFormulas |
| M4 | "ВВГ 3х1.5" 100 m and "ВВГ 5х16" 50 m, same name | One line of 150 | Two lines | 1985 | KeepsDifferentMarksApart |
| M5 | Header "Позиция" before "Наименование" | Item names become 1, 2, 3 | Real names | 1942 | TakesNameNotPosition |
| M6 | Empty first header | Quantity taken from column 1 (1, not 100) | 100 | 1937, 1954 | WithEmptyHeaderTakesQuantity |
| M7 | "Объект: ЖК Север" row above the header | Quantity 0 plus a bogus item "Наименование" | 100 | 1918-1931 | SkipsRowsAboveHeader |
| M8 | Remark "всего на объект" | Row dropped | 3 | 1973 | KeepsItemWithWordTotalInRemark |
| M9 | "Стоимость ед." and "Стоимость всего" | 50 | 5000 | 1955 | SumsTotalCostNotUnitPrice |
| M10 | Hidden draft sheet comes first | Draft summed, visible sheet ignored | Visible sheet | 1914 | DoesNotUseHiddenSheet |

### Critical: spec extraction and inspection
| id | Input | Engine | Expected | Where | Slot |
|---|---|---|---|---|---|
| R1 | `state="visible"`, written explicitly by **every openpyxl file** | Sheet treated as hidden, 0 items, complete=true | 100 (ECMA 18.2.19) | Pro 541, 601, 656, 759, 1080 | explicitVisibleStateIsNotHidden |
| R2 | First item "Оборудование вентиляционное", unit "ед." | Taken as a second header line and lost | 2 | Pro 805-813 | firstItemIsNotTakenForHeader |
| R3 | "всего" in a remark, or "Датчик Total Pressure" | Item skipped as a total | Kept | Pro 392-404, 896-902 | wordTotalInRemarkKeepsItem |
| R4 | Quantity header "Объем" ("Кол, шт" and a header below row 40 behave the same) | 0 items, complete=true | Items, or complete=false | Pro 704-711, 774, 1030 | unreadTableIsNotComplete |
| R5 | Prefixed XML file | inspect: 0 sheets, ok=true | 1 sheet or an error | Pro 229+ | prefixedFilesAreNotReportedEmpty |
| R6 | Cells without the `r` attribute | 0 cells, complete=true; a targeted edit adds a duplicate row 1 | 3 cells (ECMA) | Model 604-606, Eval 2333 | cellsWithoutReferencesAreRead |
| R7 | Rich text in `inlineStr` | Read as empty | "Cable" (ECMA) | Model 674-678 | richInlineStringIsRead |

### Critical: formulas reported as "evaluated" with a wrong value
| id | Input | Engine | Expected (source) | Eval line | Slot |
|---|---|---|---|---|---|
| F1 | `2^3^2` | 512 | 64 (MS) | 806-820 | powerIsEvaluatedLeftToRight |
| F2 | SUBTOTAL over nested SUBTOTALs | 200 | 100 (MS) | 1567-1580 | subtotalIgnoresNestedSubtotals |
| F3 | SUBTOTAL(9) with filtered rows | 15 | 5 (MS) | 1573 | subtotalExcludesFilteredRows |
| F4 | `ROUNDUP(9520.79,2)`, `ROUNDDOWN(285.28,2)`, `ROUND(9808.675,2)` | 9520.8, 285.27, 9808.67 | 9520.79, 285.28, 9808.68 (hand) | 1612-1635 | roundingKeepsMoneyAmounts |
| F5 | `"5"=5`, `"10">9`, `TRUE>"zzz"` | TRUE, FALSE, FALSE | FALSE, TRUE, TRUE (type order; `formulas` agrees on 1 and 3) | 697-741 | comparisonRespectsTypes |
| F6 | VLOOKUP/MATCH/XLOOKUP of text "7" against number 7 | Match | #N/A (MS) | 1877-1931, 1965, 2008-2015 | lookupDoesNotMatchTextWithNumber |
| F7 | VLOOKUP(">5") | Works as a condition | Literal text (MS) | same | lookupKeyWithOperatorSignIsText |
| F8 | VLOOKUP("") | Finds a blank cell | #N/A | same | lookupOfEmptyTextDoesNotMatchBlankCell |
| F9 | `SUMIF(A1:A3,">1",C1)` | 5 | 6 (MS) | 1751-1777; AVERAGEIF 1780 has the same pattern | sumifUsesShapeOfCriteriaRange |
| F10 | COUNTIF with ">=01.01.2020" or ">1,5" | 0 | 1, or a refusal (locale-dependent) | 1293-1302, 1446-1457 | dateAndCommaCriteriaAreNotSilentlyZero |
| F11 | Formula pointing to a blank cell, then AVERAGE/COUNT/ISBLANK | Treated as blank: 4 | 0 is a value: 2 (hand) | 414-433, 2623-2637 | referenceToBlankCellIsZero |
| F12 | TEXT with `#,##0.00`, `0000000`, a date mask, a unit suffix | 1234.57, 1234, 45292, 12.50 | 1,234.57, 0001234, 2024-01-01, 12.50 kg (MS) | 2199-2224 | textFormatsAreAppliedOrRefused |
| F13 | 1.380649E-23*1E23; `1E-13=0` | 0; TRUE | 1.380649; FALSE | 133, 733 | smallConstantsAreNotZero |
| F14 | `{=A1:A3*10}` after editing A2 | SUM stays 60 | 1040 or a refusal (hand) | 431; Model 645-648 | arrayFormulaMembersAreRecalculated |
| F15 | Cell that depends on a circular reference | Computed from the old cache (or 0), "evaluated" | Refusal, as for INDIRECT dependents | 477 (cache fallback), 2578-2588 (order) | cellsBehindCycleAreRefused |

### Major
| id | Input | Engine | Expected | Where | Slot |
|---|---|---|---|---|---|
| J1 | Chain of 10000 `=A(n-1)+1` cells, 1 MB stack | Crash; 5000 cells pass | No crash | Model 948-972 | longDependencyChainDoesNotCrash |
| J2 | 4000 nested parentheses (hostile file) | Crash | Error | Eval parser | deeplyNestedFormulaDoesNotCrash |
| J3 | 2000 running totals | 11-16 s (1000 rows: 1.3 s) | Under 4 s (my threshold) | Model 209-212 | runningTotalsAreFast |
| J4 | `SUM("5",15,TRUE)`, AVERAGE, MAX with typed arguments | 15 | 21 (MS) | Eval 1075-1086 | directTextAndLogicalArgumentsCount |
| J5 | COUNTA/COUNT over a range with an error | #DIV/0! | 3 / 2 (MS) | Eval 1028-1036 | countFunctionsAcceptErrors |
| J6 | AND/OR over a range with text | #VALUE! | TRUE (MS) | Eval 1681-1692 | andOrIgnoreTextInReferences |
| J7 | `COUNTIF(A1,1)` | #VALUE! | 1 | Eval 1009, 1735 | countifAcceptsOneCell |
| J8 | COUNTIF with a blank criterion cell | 1 | 0 (MS) | Eval 1306 | blankCriterionMeansZero |
| J9 | `FLOOR(2.5,-2)`, `CEILING(2.5,-2)`; CEILING.MATH with 3 arguments | 4, 2; #VALUE! | #NUM!, #NUM!; -6 (MS) | Eval 2032-2052 | floorCeilingSigns |
| J10 | XLOOKUP with if_not_found omitted | Empty | #N/A (MS) | Eval ~2008 | xlookupWithOmittedNotFoundGivesNA |
| J11 | Row insert with cell notes | Notes stay at the old address, no warning | Moved or reported | Pro row edit | insertRowsMovesOrReportsComments |
| J12 | `audit_excel_formulas`, one row with `=B4*C5` | "ok", no issues, although the schema promises this check | Issue | Pro 1193-1228 | auditFindsInconsistentFormula |
| J13 | Quantity with an empty name | Row dropped, complete=true | Reported | Pro 1016-1023 | quantityWithoutNameIsReported |
| J14 | "Масса единицы, кг" | Unit = "12.5" | Not a unit | Pro 704-711 | massColumnIsNotUnit |
| J15 | ISO date cell (`t="d"`) | Treated as 0 | 45293 or a refusal (ECMA) | Model cell read | isoDateCellIsNotTreatedAsBlank |

### Minor
- With slots: 
  - `LEFT("abc",1.9)` and a VLOOKUP index of 2.9 are not truncated (integerArgumentsAreTruncated).
  - A cache the engine wrote itself is reported stale, Eval 2288, 2408 (ownCacheIsNotStale).
  - calcPr is placed after extLst, Eval 2413-2423, Pro 2505-2510 (calcPrIsInsertedInSchemaOrder).
  - Links from other sheets are not updated after a row insert (insertRowsUpdatesLinksFromOtherSheets).
- Confirmed by probe only, no slot:
  - `SUMPRODUCT(A1:C1,C1:C3)` gives 5 instead of #VALUE!.
  - `"5%"+0` gives #VALUE!; `1E20&""` gives "1e+20".
  - A formula string result "#5" is classified as an error.
  - Extraction accepts quantity "inf".
  - build renames sheet "ЭОМ/ОВ" but not the formulas that refer to it.
  - build drops object keys that do not match the headers.
- Suspected (code reading only): inspect shows `=SHARED_FORMULA_0` for dependent shared cells.

## 2. Causes and smallest fixes
- **X1-X3:** the shared-formula shift is a regex that ignores quoted sheet names and whole-column references, and editing the master drops the only definition. Shift with the formula tokenizer, and expand the whole group before editing any member.
- **X4:** strings are always stored as text. Allow numbers in the schema and convert plain numeric strings, except codes.
- **X5, R5:** lookups use tag names. Use namespace-aware reading and create elements with the parent's prefix, or refuse such files.
- **X6-X9:** `toDouble` accepts anything numeric-looking. Convert only when the number prints back to the same string and is finite with at most 15 digits. Strip characters illegal in XML and write booleans as `t="b"`.
- **M1-M10:** merging has its own weaker parser. Build it on `extractSpecificationItems`, add the mark to the key, and pass on uncertain items and warnings. This fixes most of the group once R1-R4 are fixed.
- **R1:** hidden means only `hidden` or `veryHidden`. Five one-line changes.
- **R2, R3:** require a second header row to have no numeric quantity. Treat a row as a total only if its name or first text cell starts with the keyword and the row has no unit.
- **R4, J13:** add the missing header words, and set complete=false when a non-empty sheet has no recognised table or a quantity row is dropped.
- **R6, R7, J15:** use the implicit position when `r` is missing, join `<r><t>` runs, and convert ISO dates or refuse.
- **F1:** make parsePower a left-associative loop.
- **F2, F3:** skip cells whose formula is SUBTOTAL/AGGREGATE. With an active autoFilter, exclude its hidden rows for codes 1-11 too.
- **F4:** the fixed 1e-12 tolerance is too small for large amounts. Use a tolerance relative to the scaled value, or round via a 15-digit decimal string.
- **F5-F8:** compare by type rank (number < text < logical) and use a separate exact-match routine for lookups instead of the COUNTIF criteria code.
- **F9, J7, J8:** resize sum_range from its first cell, accept a single cell as a range, and treat a blank criterion as 0.
- **F10, F12:** return `requires_external_recalc` for unsupported criteria and formats.
- **F11:** convert an empty final result to 0 in evalFormula.
- **F13:** remove the 1e-15 flush and compare at 15 significant digits.
- **F14:** mark all cells inside an array `ref` as dependents, or refuse them.
- **F15:** cyclic cells are evaluated last, so their dependents fall back to the cache. Register cyclic cells as refused before the main loop.
- **J1-J3:** use an iterative DFS, a parser depth limit (Excel allows 64 levels), and a QSet instead of linear search.
- **J4-J6, J9, J10:** distinguish typed arguments from references, ignore errors and text in references per MS, and check signs and omitted arguments.
- **J11:** shift comment addresses, or at least warn.
- **J12:** compare formulas in relative form with their column neighbours.
- **J14:** exclude "масса" headers from unit detection.

## 3. Checked and correct
- Formula battery: 237 cases, 156 correct and 72 wrong. Of the other 9, two were typos in my script, rechecked and correct; the rest are not counted as defects. The `ok_formulaValues` slot keeps 51 cases.
- ROUND family: 7163 of 7200 random cases correct; the 37 wrong ones are F4.
- Names, structured references, sheet names: 14 cases correct. Cycles, INDIRECT and `SUM(Sheet!B:B)` are honestly refused.
- Row insert/delete: 8 scenarios correct for `$` references, cross-sheet formulas, names, print area, merges, conditional formatting, data validation, tables, charts and #REF!. Untouched package parts stay identical.
- Plain extraction, merge and build cases are correct, including uncertain items and total rows.

**Not checked:** opening in real Excel (not installed), 1904 dates, pivot tables on the edited sheet, table header edits, .xls conversion, `readWorkbookForCompare`, `renderHtmlPreview`, VBA/image preservation, cancellation.

**Limits of the evidence:** J1/J2 were measured on Linux with a 1 MB thread stack, the Windows default size, not on Windows itself. The `formulas` package makes the same float errors as the engine on F4, so those expected values rest on decimal arithmetic. ROUNDUP/ROUNDDOWN of amounts that already have two decimals are the unarguable cases.

## 4. Questions for the owner
- Quantity "1,250" is read as 1.25. Is that intended?
- With "Кол. на 1 этаж" and "Кол. всего", the first column is used. Which should win?
- Should merge unify "м" and "м.", and should ИТОГО add different units together?
- `0^0` gives 1; my recollection is that Excel gives #NUM! (unverified reference; `formulas` gives 1).
- Inserting a row just above a total extends SUM on the same sheet, but not names, charts or SUMs on other sheets. Is that acceptable?
- Deleting the top row of a merged area loses its value.

Suggested order: R1 (tiny fix, affects every openpyxl file), X1-X4, the M group, then F1-F15.
