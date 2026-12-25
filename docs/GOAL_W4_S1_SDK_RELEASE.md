# W4 Stream 1 — Binary `AiCore SDK`, Lifecycle Isolation & Automated Releases

- **Branch:** `goal/w4-sdk-and-releases` (branched from `origin/main`)
- **Spec:** [docs/specs/PREBUILT_SDK_VPROJECT_SPEC.md](specs/PREBUILT_SDK_VPROJECT_SPEC.md)
- **Playbook:** [docs/AUTONOMOUS_GOAL_PLAYBOOK.md](AUTONOMOUS_GOAL_PLAYBOOK.md)
- **CI Gates (`gh run watch --exit-status`):** after `S1-02`, after `S1-04`, and final after `S1-06` (including `release.yml`).

## Iron Parallel-Work Boundary

**ALLOWED:**
- `src/core/AiCore_global.h`, `src/ui/AiCoreUi_global.h`
- `src/core/AiCoreSdk.{h,cpp}`
- `src/core/AiHostBridge.{h,cpp}`
- `src/ui/AiChatDockWidget.{h,cpp}` (public `#include` minimization / Pimpl isolation only)
- `ai_core_use.pri`
- `CMakeLists.txt` (only `AiCoreSdk.{h,cpp}`, `AiCoreSdkTests`, and end-of-file `install()` / Release PDB block)
- `src/core/AiCore.pri` (only `AiCoreSdk.{h,cpp}`)
- `AiCoreAll.pro`, `tools/verify.ps1`, `tools/verify_linux.sh` (additive wiring for `AiCoreSdkTests` and external SDK sample verification)
- `tests/tst_AiSdkIsolation.cpp`, `tests/AiCoreSdkTests.pro`
- `tools/package_release.ps1`, `tools/package_sdk.ps1`, `tools/fetch_aicore_sdk.ps1`
- `.github/workflows/ci-windows.yml`, `.github/workflows/release.yml`
- `examples/sdk_dms_host_sample/**`
- `docs/GOAL_W4_S1_SDK_RELEASE.md`

**FORBIDDEN:** `AiChatSessionPane.*`, `AiPlanReviewDialog.*`, `AiAgentService.*`, `AiAgentToolSchemas.cpp`, `AiDomainGuide.*`, `src/core/runtime/*`, `src/core/documents/*`, `AiWordProEngine.*`, `dwg_core/**`, `AiDwgEngine.*`, `src/core/engineering/*`, `tests/tst_AiCore*.cpp`, `cli/*`, `app/*`.

---

## Queue Status (`S1-01 .. S1-06`)

| ID | Status | Deps | Commit | Card & DoD |
|---|---|---|---|---|
| `S1-01` | `[x]` | — | `7a3d996` | **ABI Contract, `AiCoreSdk` Isolation Config & `AiChatDockWidget.h` Cleanup.** Add `AICORE_SDK_VERSION_STR`, `AICORE_ABI_VERSION`, `aiCoreAbiVersion()`, `aiCoreSdkVersion()`, `aiCoreVerifyHostAbi()`, `AiSdkInitConfig`, `AiCoreSdk::initialize()` / `reset()` / `probeRuntimeCapabilities()`. Minimize public `#include`s in `AiChatDockWidget.h` via forward declarations + Pimpl. Create `AiCoreSdkTests` (`tests/tst_AiSdkIsolation.cpp`, `tests/AiCoreSdkTests.pro`) wired into `CMakeLists.txt`, `AiCoreAll.pro`, `verify.ps1`, `verify_linux.sh`. DoD: external TU compiles `AiChatDockWidget.h` without private headers; ABI match/mismatch and isolated path tests pass. |
| `S1-02` | `[x]` | `S1-01` | `92e34fb` | **Thread-Safe Host Lifecycle (`AiHostRegistry`, `AiHostScopeGuard`, Provider Validation).** Replace mutex with `QReadWriteLock`, add duplicate `providerId()` guard (`tryRegisterToolProvider`), `validateRegisteredProviders()`, `AiHostScopeGuard` (RAII with `waitBackgroundIoIdle`), and default `IAiHostBridge` integration with `AiCoreSdk::config()`. DoD: multithreaded stress test, duplicate/conflict detection, and scope-guard IO drain pass. **CI Gate #1 PASSED (`51799471129`).** |
| `S1-03` | `[x]` | `S1-01` | `4e122f3` | **Prebuilt Binary `AiCore SDK` Packaging.** End-of-file CMake `install()` + `AiCoreConfig.cmake`/`AiCoreConfigVersion.cmake` + MSVC Release PDB (`/Zi /FS`, `/DEBUG /OPT:REF /OPT:ICF`, preserving delay-load `Qt6Pdf.dll`). Implement `tools/package_sdk.ps1` (split Release/Debug ZIPs, `net48` `AiDwgCore`, `aicore_sdk.pri`, `sdk_manifest.json` with SHA-256), `tools/fetch_aicore_sdk.ps1` (`aicore-sdk.json`, idempotent cache, `AICORE_SDK_DIR`), and `ai_core_use.pri` SDK delegation. DoD: valid SDK layout, manifest SHA-256 100% match. |
| `S1-04` | `[x]` | `S1-02`, `S1-03` | `ddc9553`, `48b9aac` | **Standalone DMS Host Emulator `examples/sdk_dms_host_sample`.** Zero relative paths to `../../src/`. Both `CMakeLists.txt` (`find_package(AiCore CONFIG REQUIRED)`) and `SdkDmsHostSample.pro` (`include(aicore_sdk.pri)`). Mock SQLite DMS (`plot_id` DWG+XRef+`.ctb`+`.xlsx`), DLP catalog, admin policy, 4 DMS tools (`dms_archive` group), `buildHostPlanDiffRows`, `AiDwgCore` inspection, offscreen `AiChatDockWidget`, clean `AiHostScopeGuard` teardown. Automated temp-dir build/run on Linux & Windows CI (CMake + qmake). **CI Gate #2 PASSED (`51808550497`).** |
| `S1-05` | `[x]` | `S1-01` | `acd604d`, `4170f09`, `1334305`, `6da5048` | **Hardened Portable Windows Package (`tools/package_release.ps1` v2).** Default `-DwgFramework 'net48'`, `windeployqt --release --compiler-runtime`, guaranteed critical plugins (`qwindows`, `qoffscreen`, `qschannelbackend`, `qsqlite`, `qjpeg`, `qsvg`, `qico`, `qsvgicon`, `qmodernwindowsstyle`), VC++ redist DLLs, `examples/house_2f_pilot`, `START_HERE_RU.txt`, `AiEngineer.cmd`/`AiCoreCheck.cmd`, `-ZipPath`, `-HeadlessOnly`. Hardened `-SmokeTestBundle` with stripped `PATH` verifying 6 autonomy checks (manifest, TLS/SQLite-FTS5/JPEG probe, `AiDwgCore --self-test`, `AiCoreCheck` manifest check, `AiCoreCheck --mcp` JSON-RPC handshake, `AiEngineer --local-pilot --smoke-test`). |
| `S1-06` | `[x]` | `S1-03`, `S1-04`, `S1-05` | `023a7d6` | **Automated Artifacts & GitHub Releases (`.github/workflows/release.yml`).** Windows portable GUI + CLI/MCP + split Release/Debug SDKs + external `sdk_dms_host_sample` verification; Linux `AiCoreCheck-*-linux-x64.tar.gz` + sample check; `SHA256SUMS.txt`; named GitHub Actions artifacts; conditional GitHub Release publication on tags `v*` / `publish_github_release`. **Final CI Gate #3 PASSED:** `EngiCore Windows CI` (`51821220273`) & `EngiCore Release & Artifacts` (`51821220274`). |

---

## Card Details & Acceptance Notes

### S1-01 — Binary ABI Contract, `AiCoreSdk` Isolation Config & `AiChatDockWidget.h` Cleanup
- `src/core/AiCore_global.h`: `AICORE_SDK_VERSION_MAJOR/MINOR/PATCH`, `AICORE_SDK_VERSION_STR "1.0.0"`, `AICORE_ABI_VERSION 1`, `aiCoreAbiVersion()`, `aiCoreSdkVersion()`, `aiCoreVerifyHostAbi(int, QString *)`.
- `src/ui/AiCoreUi_global.h`: includes `AiCore_global.h`, defines `AICOREUI_ABI_VERSION` and `AICOREUI_SDK_VERSION_STR`.
- `src/core/AiCoreSdk.{h,cpp}`: `AiSdkInitConfig` + `AiCoreSdk::{initialize,reset,isInitialized,config,resolvedDwgCoreSearchPaths,resolvedDwgCoreExecutable,resolvedShxDirs,probeRuntimeCapabilities}`.
- `src/ui/AiChatDockWidget.{h,cpp}`: remove internal `#include`s (`AiAgentService.h`, `AiCronSchedule.h`, `AiLlmClient.h`, `AiPrivacyShield.h`, `AiSessionsSidebar.h`, `AiSettingsDialog.h`, `AiTranscriptRenderer.h`), replace `mSettings`/`mExecutionMode` with Pimpl `std::unique_ptr<Private> d`, move `onPaneGlobalPrefsChanged` and `onScheduledTaskTriggered` to `private:`.
- `tests/tst_AiSdkIsolation.cpp` + `tests/AiCoreSdkTests.pro`: top-level `#include "AiChatDockWidget.h"` compile proof; ABI, isolation, dock header, and runtime capabilities probe tests.

### S1-02 — Thread-Safe Host Lifecycle (`AiHostRegistry`, `AiHostScopeGuard`, Provider Validation)
- `src/core/AiHostBridge.{h,cpp}`: `QReadWriteLock(QReadWriteLock::Recursive)`, `acquire`/`acq_rel` generation counter, `tryRegisterToolProvider`, `validateRegisteredProviders`, `AiHostScopeGuard`, and `localSharedPromptsJsonPath()` respecting `AiCoreSdk::config().appDataRootDir`.
- **Gate #1:** `EngiCore Windows CI` green on `goal/w4-sdk-and-releases` (`51799471129`).

### S1-03 — Prebuilt Binary `AiCore SDK` Packaging
- End of `CMakeLists.txt`: MSVC Release PDB (`/Zi /FS`, `/DEBUG /OPT:REF /OPT:ICF`), `install()` + `AiCoreConfig.cmake` + `AiCoreConfigVersion.cmake`.
- `tools/package_sdk.ps1`, `tools/fetch_aicore_sdk.ps1`, `ai_core_use.pri`.

### S1-04 — Standalone DMS Host Emulator `examples/sdk_dms_host_sample`
- Out-of-tree sample built against packaged SDK using CMake and qmake.
- **Gate #2:** `EngiCore Windows CI` green on `goal/w4-sdk-and-releases` (`51808550497`).

### S1-05 — Hardened Portable Windows Package (`tools/package_release.ps1` v2)
- Self-contained `net48` `AiDwgCore`, full Qt6 plugins + VC++ CRT, demo pilot, root launchers, `-ZipPath`, `-HeadlessOnly`, 6-check `-SmokeTestBundle`.
- PowerShell 5.1 fixes: UTF-8 BOM + ASCII dash (`4170f09`), short temp dir & stdout/stderr failure dumps (`1334305`), and `-WorkingDirectory $dwgOutDir` for Smoke 3/6 (`6da5048`).

### S1-06 — Automated Artifacts & GitHub Releases (`.github/workflows/release.yml`)
- Windows & Linux artifact jobs, `SHA256SUMS.txt`, conditional `gh release create`, verified artifact list in Actions.
- **Gate #3 PASSED on `6da5048`:**
  - `EngiCore Windows CI` (`51821220273`): Hygiene & C# CAD (`3m20s`), Linux C++ / Qt6 (`13m18s`), Linux .NET 8 CAD (`1m8s`), Full C++ / Qt 6.10 (`24m53s`).
  - `EngiCore Release & Artifacts` (`51821220274`): Linux Headless (`6m1s`), Windows Portable/CLI/Split SDK (`20m24s`), Checksums (`9s`).
- **Verified downloadable GitHub Actions artifacts (`51821220274`):**
  - `AiEngineer-win64-portable` — `55,170,697` bytes
  - `AiCoreCheck-win64-cli-mcp` — `50,279,040` bytes
  - `AiCoreSDK-win64-release` — `78,428,551` bytes
  - `AiCoreSDK-win64-debug` — `74,193,491` bytes
  - `AiCoreCheck-linux-x64` — `73,371,743` bytes
  - `SHA256SUMS` — `468` bytes

---

## Known Upstream Follow-up (Out of Boundary)
- **`dwg_core/Rendering/ShxFontReader.cs:98` (`dwg_core/**` is outside this stream's boundary):** `envDirs.Split(new[] { ';', ':' }, StringSplitOptions.RemoveEmptyEntries)` splits `AICORE_SHX_DIRS` on `:` even on Windows, breaking drive-letter paths (e.g. `C:\...` becomes `"C"` and `"\..."`, resolved against the current drive instead of `C:`). In `tools/package_release.ps1` Smoke 3/6 (`6da5048`), we run `AiDwgCore.exe --self-test` with `-WorkingDirectory $dwgOutDir` (same drive as `--out-dir`) without modifying `dwg_core/**`. Recommended CAD-stream fix: split on `Path.PathSeparator` (or only split on `:` on non-Windows hosts).
