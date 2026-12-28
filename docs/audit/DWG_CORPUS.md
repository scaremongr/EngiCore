# Public DWG/DXF corpus: result

The engine does not crash on real files, and it reads their entities correctly. Plotting does not match the authors' PDFs: **verify-corpus passed 0 of 17 cases**. The largest single cause is a paper-unit bug that hits nearly every imperial drawing.

Engine tested: commit 46a4b43 (HEAD of `C:\1_WORK\EngiCore-audit`), net8.0, on Linux and on Windows. No product code changed, no commits.

## 1. Corpus
There are 54 drawings: 49 DWG and 5 DXF. `D:\EngiCore_corpus` takes 360 MB in total, 76 MB of it downloads.

| Discipline | Files | | Version | Files |
|---|---|---|---|---|
| electrical | 10 | | AC1032 (2018+) | 23 DWG + 2 DXF |
| civil | 8 | | AC1027 (2013) | 8 DWG + 1 DXF |
| structural | 8 | | AC1024 (2010) | 8 DWG |
| architectural | 8 | | AC1021 (2007) | 7 DWG |
| mechanical | 5 | | AC1014 (R14) | 2 DWG + 2 DXF |
| plumbing | 4 | | AC1009 (R11) | 1 DWG |
| HVAC | 4 | | | |
| LibreDWG test files | 7 | | | |

**Reference PDFs:** I viewed 22 DWG/PDF pairs side by side and accepted 17 as references.
- **Weaker among the 17:** `wsdot-j21.20-01` and `wsdot-j80.10-01` (the DWG lacks the seal block), `irvine-title-sheet` and `irvine-plan-profile` (loose ATTDEF fields differ).
- **Not used as references:**
  - `school-section`: the PDF is a screenshot.
  - `wsdot-e02`: different sheet content.
  - `beaverton-735`: different revision.
  - `steel-framing`: match uncertain.
  - `steel-connections`: plotted from another frame.

## 2. Run results
- **Linux:** 54 files x 3 operations (inspect, render, export_vector), 60 s limit, 6 parallel.
  - 158 OK, 0 crashes.
  - 3 errors, all `aceb10-r11`: an honest "version not supported: AC1009".
  - 1 timeout (defect 13).
  - Typical time 0.3-4.6 s, memory 43-324 MB.
- **Windows:** export_vector on 54 files took 0.1-1.7 s each; only `aceb10-r11` failed.
- **Entity counts against LibreDWG + ezdxf:** exact for 47 of the 48 DWG files of R14 or later. `example-r14.dwg` gives 69 against 70; I did not identify the missing entity.

## 3. verify-corpus: 0 of 17 passed, 0 errors
Default thresholds: SSIM 0.90, text recall 0.90, drift 5 mm. Linux used a PyMuPDF-based `mutool` stand-in as rasterizer. Windows had no external rasterizer, so it used the built-in `pdfpig_skia`.

| Case | SSIM Linux | SSIM Windows | Ink SSIM Linux | Page, engine / reference (mm) |
|---|---|---|---|---|
| school-column | 0.974 | 0.738 | 0.587 | 297x420 / same |
| school-footing | 0.971 | 0.833 | 0.570 | same |
| school-beam | 0.964 | 0.815 | 0.662 | same |
| school-plan | 0.905 | 0.823 | 0.352 | same |
| boat | 0.841 | 0.731 | 0.206 | 420x297 / same |
| pavement-words-and-symbols | 0.812 | 0.815 | 0.063 | 297x420 / 216x279 |
| irvine-title-sheet | 0.792 | 0.757 | 0.064 | 420x297 / 914x610 |
| beaverton-4001 | 0.788 | 0.747 | 0.086 | 297x420 / 216x279 |
| floorplan-elev | 0.740 | 0.717 | 0.093 | 420x297 / 279x216 |
| foundation | 0.726 | 0.664 | 0.074 | 297x420 / 216x279 |
| wsdot-j21.20-01 | 0.696 | 0.780 | 0.072 | 420x297 / 432x279 |
| beaverton-630-1 | 0.684 | 0.504 | 0.085 | 297x420 / 216x279 |
| storm-drain-junction-box | 0.654 | 0.617 | 0.056 | 420x297 / 279x216 |
| curb-inlet | 0.646 | 0.614 | 0.058 | 420x297 / 279x216 |
| irvine-landscape | 0.633 | 0.620 | 0.069 | 420x297 / 1067x762 |
| irvine-plan-profile | 0.588 | 0.569 | 0.126 | 420x297 / 914x610 |
| wsdot-j80.10-01 | 0.491 | 0.490 | 0.071 | 420x297 / 432x279 |

Eight references contain no text words (SHX or outlined text), so recall means nothing there (defect 14). The two WSDOT files store 0x0 paper, so their fallback page is legitimate.

**Effect of defect 1 alone:** I corrected only the paper unit in DXF copies.

| Case | SSIM before / after | Ink SSIM before / after |
|---|---|---|
| irvine-title-sheet | 0.792 / 0.940 | 0.06 / 0.61 |
| pavement-words-and-symbols | 0.812 / 0.928 | 0.06 / 0.44 |
| irvine-landscape | 0.633 / 0.831 | 0.07 / 0.36 |
| beaverton-630-1 | 0.684 / 0.811 | 0.09 / 0.30 |

`curb-inlet`, `storm-drain-junction-box`, `foundation` and `floorplan-elev` barely changed, so other defects remain there.

## 4. Defects, by severity
**Commands**
- **CMD:** `dotnet D:\EngiCore_corpus\tools\winbin\AiDwgCore.dll --req q.json --res r.json`, where q.json is `{"op":"export_vector","file_path":"<file>","format":"pdf","output_path":"<out>.pdf"}`. For `inspect` and `render`, change `op`; the exact requests are in `D:\EngiCore_corpus\runs\out\<id>_dwg\*.req.json`.
- **MIN:** `D:\EngiCore_corpus\runs\min\`, my small synthetic files, run with CMD.

Code paths are relative to `C:\1_WORK\EngiCore-audit\dwg_core`. "Confirmed" means reproduced; the cause is marked separately where it is only suspected.

| # | Severity | File | Observed / expected | Code | Status |
|---|---|---|---|---|---|
| 1 | Critical | Most imperial files; MIN `inch_units_mm_values.dxf` | Paper size is stored in mm even when units are inches, but the engine multiplies it by 25.4. 215.9 becomes 5484 mm, is rejected, and the page silently becomes A3 with plot window, scale and rotation dropped. The response still says scale 1:1. Expected: Letter, ARCH D and so on. | DwgRenderer.cs:1381 and :1687; same factor on margins, origin and scale (~1430-1476) | Confirmed: the same page with units=mm gives 215.9x279.4 |
| 2 | Critical | `example-r14.dxf` | 2 entities read and 0 drawn, `ok:true`, only generic parser warnings. ezdxf reads 67 in model space. export_vector does set `empty_output:true`. | DwgHelpers.cs:170 (`DxfReader.Read`, ACadSharp) | Confirmed; exact cause in the library not found |
| 3 | High | `boat`, `atmos-dc22s`, `building-27mb`, `visualization_-_aerial` | 3D solids and extruded surfaces are not drawn and nothing says so. `boat`: the vessel is missing from all 4 viewports, yet render returns `complete:true` with no warnings. `atmos`: 58 of 60 entities missing. | DwgRenderer.cs:2741 (no branch for solids), :236-240 | Confirmed |
| 4 | High | `blocks_and_tables_-_metric.dwg`; MIN `attr.dxf` | Attributes flagged invisible are printed (prices, manufacturers over the plan). The file has 411 such attributes and ATTMODE=1. | DwgRenderer.cs:3228 checks only `IsInvisible` (code 60), not the attribute flag (code 70, bit 1) | Confirmed |
| 5 | High | `gost-ugo-auto`, `beaverton-4001`; MIN `attr.dxf` | A single word wider than its MText box is broken by letters: "TV1" to T/V/1, "(PE)" to (/P/E/), sheet number "4001" to 400/1 (Windows) or 40/01 (Linux). AutoCAD does not break words. Exact split depends on the font. | Core/TextMetrics.cs:334, :350, :359 (`AppendBrokenToken`), called from DwgRenderer.cs:5798 | Confirmed |
| 6 | High | `foundation`, `beaverton-630-1`, `beaverton-4001`; MIN | Formatted MText and multi-line leaders have a minimum height of 0.1 drawing units: 0.06 text prints 1.67x too large, 0.08 text 1.25x. Affects inch-based sheets. | Rendering/MTextRichRenderer.cs:164, :447 | Confirmed |
| 7 | High | `beaverton-4001`, `curb-inlet`, `beaverton-630-1`; MIN `hatch.dxf` | Hatches silently lose lines: a 480-unit ANSI31 square gets 90 lines instead of ~428, a 240-unit one 90 instead of ~214. Basket pattern is broken; AR-CONC becomes scribble. | DwgRenderer.cs:3552-3600, :3770, :4001. Scribble suspected from the 0.18 minimum dash at :3809 | Line loss confirmed; scribble visible, cause suspected |
| 8 | High | `wsdot-j80.10-01`, `steel-connections`; MIN | The diameter sign U+2205 prints as "?" ("?1 RED"), on Windows and Linux. `%%c` is fine. | Rendering/PdfVectorCanvas.cs:971, :1940 | Confirmed |
| 9 | High | `curb-inlet`, `floorplan-elev`, any layout with margins | Layout plots ignore the unprintable margin, so the sheet shifts by about 4-18 mm. `curb-inlet`: stored paper corner is -0.25 in = -(margin 5.027 + origin 1.323)/25.4; the engine uses -0.052. Margins must also be permuted when rotated. Currently hidden by defect 1. | DwgRenderer.cs:1580-1581 | Confirmed on a copy with units corrected |
| 10 | Medium | `beaverton-630-1`, `beaverton-4001`, `curb-inlet`, `pavement`, `foundation`; MIN | MText indents and tabs (`\pi,l,t`) are ignored: notes lose the hanging indent, title-block text leaves its cell. | MTextRichRenderer.cs, `ApplyParagraphFormatting` (~552) handles only `q` | Confirmed |
| 11 | Medium | `steel-connections`, `steel-framing` | Stacked fractions are shrunk twice and hard to read: 6.1 pt against 9.5 pt in the reference. | MTextRichRenderer.cs:585, :976 | Confirmed |
| 12 | Medium | Many files with empty Layout1/Layout2 | `complete:false`, `limit_reached:true` only because unused layouts were not rendered, while real omissions (3, 7) are not reported. | DwgRenderer.cs:232-240 | Confirmed |
| 13 | Medium | `architectural_-_annotation_scaling_and_multileaders` | A missing SHX font is searched on disk at every text measurement. Render exceeds 60 s on slow storage (the WSL mount), 1 s on native ext4; Windows export took 1.6 s. Network drives are at risk. | Rendering/ShxFontReader.cs:75, :85 | Confirmed |
| 14 | Medium | verify-corpus itself | (a) Reference without text words gives recall 0 and an automatic FAIL; school-beam/column/footing fail only for this on Linux. (b) A page-size mismatch is not a failure criterion; the image is just resized. (c) The built-in Windows rasterizer scores much lower (0.74 against 0.97). (d) Drift reaches 192 mm on school-plan although geometry lines up; suspected wrong pairing of repeated words. | Diff/PdfVisualComparer.cs:1153, :160, :255-261, pairing ~1100 | a-c confirmed, d suspected |
| 15 | Low | `irvine-title-sheet`, `irvine-plan-profile` | Loose ATTDEFs: title-sheet prints the default value where the reference shows the tag; plan-profile omits all 4. | DwgRenderer.cs:2592 | Visible; code suspected |
| 16 | Low | `school-beam`; `beaverton-630-1`, `-4001`; `school-*` | Table borders dashed instead of solid; `\T1.7` tracked text about 2x too wide; lines heavier than in the reference. | Not located | Visible, cause unknown |

**Fix order:** do 1 and 9 together, because fixing 1 exposes 9. Also, `beaverton-4001` (tested) then exports a blank page, and `pavement` may too if its Model tab is plotted: the saved plot window lies outside the content. The engine does flag `empty_output:true`, but falling back to extents would be safer.

**Not counted as defects:** missing CTB, PC3, SHX and XREF files are reported honestly; R11 is refused honestly; yellow/green darkening on white is deliberate.

## 5. Could not check
- **No AutoCAD here:** the authors' PDFs are the only ground truth, and their original CTB and SHX files are missing. Colour, lineweight and text-width differences are therefore not conclusive.
- **Not found in public sources:** drawings with SPDS or other proxy objects, multi-file XREF sets, and GOST drawings with an author's PDF. The two GOST files have no PDF.
- **UBC combined PDF:** its pages were not matched to the three UBC electrical drawings.
- **Sites that refused automated access, not bypassed:** www.fs.usda.gov, engstandards.lanl.gov, topeka.org, plymouthmn.gov, an autodesk.com page, nrcs.usda.gov. Seattle CityLink (TLS failure) and cadforum.cz (404) were unreachable.
- **Licences:** most municipal, university and small GitHub sources state none. Keep the files local; do not redistribute.
- The engine self-test was not run.

## 6. Where things are
- `D:\EngiCore_corpus\SOURCES.md`: URL, licence, date, SHA-256, size, version, discipline, reference status
- `D:\EngiCore_corpus\corpus.json`: the 17 accepted pairs, ready for `--verify-corpus D:\EngiCore_corpus --out-dir <dir>`
- `D:\EngiCore_corpus\runs\vc\lin0..5` and `win0..5`: reports; `runs\side`: side-by-side images; `runs\whatif`: paper-unit experiment
- `C:\1_WORK\EngiCore-audit\tests\independent\corpus\run_corpus.py`: repro runner, untracked
- WSL Debian12: `~/engicore-audit-dwg` (build) and `~/engicore-corpus-env` (LibreDWG, ezdxf, PyMuPDF) are mine and can be deleted
