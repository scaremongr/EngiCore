# EngiCore

[Русский](README.md) · [Download](https://github.com/scaremongr/EngiCore/releases) · [User guide (RU)](docs/USER_QUICKSTART.md) · [SDK guide (RU)](docs/SDK_DMS_INTEGRATION_GUIDE.md) · [What's new in 1.0.0 (RU)](docs/RELEASE_NOTES_1.0.0.md)

EngiCore is an AI assistant for engineers that works directly with project files. It draws and edits DWG/DXF, builds 3D models, runs calculations, produces Word, Excel and PDF documents, and cross-checks them against each other. It does not need AutoCAD, MS Office or Python.

| Product | For | What it is |
|---|---|---|
| **AiEngineer** | engineers, lead engineers, document checkers | Windows desktop app: chat, file explorer, preview, CAD studio, 3D viewer |
| **AiCoreCheck** | BIM/CAD managers, developers, AI agents | command-line package checker and MCP server for Claude Desktop, Cursor, VS Code and others |
| **AiCore SDK** | PDM/DMS developers | prebuilt C++/Qt 6 libraries that embed the chat and tools in a corporate system |

The application interface is in Russian. Tools also accept requests in English, and drawings can follow ISO or ASME profiles.

## Start in one minute

1. Download `AiEngineer-<version>-win64-portable.zip` from [Releases](https://github.com/scaremongr/EngiCore/releases). If no release has been published yet, take the `AiEngineer-win64-portable` artifact from the latest successful [EngiCore Release & Artifacts](https://github.com/scaremongr/EngiCore/actions/workflows/release.yml) run. Downloading artifacts requires a GitHub login.
2. Unpack the archive into a regular folder and run `AiEngineer.cmd`.
3. The first-run wizard checks the engines, finds local models and installed CLIs, and offers to open a demo project.

You need 64-bit Windows 10 or 11. Qt, the Visual C++ runtime and the DWG engine are included.

| Archive | Contents |
|---|---|
| `AiEngineer-<version>-win64-portable.zip` | desktop app, CLI, DWG engine, three demo projects |
| `AiCoreCheck-<version>-win64-cli-mcp.zip` | CLI and MCP server without a GUI |
| `AiCoreCheck-<version>-linux-x64.tar.gz` | the same for Linux |
| `AiCoreSDK-<version>-win64-msvc2022-qt6.10.1-release.zip`, `…-debug.zip` | SDK for Release and Debug builds |

Checksums are in `SHA256SUMS.txt`.

## What it does

### DWG and DXF drawings

- Reads, builds and precisely edits drawings with its own `AiDwgCore` engine.
- Procedural drawings through `cad_script`: outlines, arrays, hatches, dimensions, tables.
- Anchors to grid axes and objects: `@axis:2+125`, `@handle:1A4.end`.
- `DwgEditSession` editing sessions with checkpoints, undo and redo, designed for drawings with 50,000 objects or more.
- Sheet checks for overlaps, tiny text and clipped views, with close-ups of problem areas.

### 3D, OpenBIM and point clouds

- Parts and assemblies from primitives, boolean operations, holes, arrays and assembly `mates[]`.
- Export to IFC4 and STEP AP214; IFC and STEP import with the built-in engine.
- Floor-plan and vertical section DXF extraction from laser point clouds (`.las` 1.2–1.4, `.ply`, `.xyz`, `.pts`) with density preview PNGs.
- Materials, mass and centre of gravity. The mass goes into the title block.
- Views and sections from 3D with hidden lines and hatching to ESKD and ISO.
- Project Twin: one model of the facility that produces plans, sections and IFC, and tracks outdated files.

### Calculations

- `AiEngineeringSolver`: expressions with SI units, matrices, linear systems, root finding, `assert` checks.
- Ready-made procedures: loads and cables (I_B ≤ I_n ≤ I_z), short-circuit currents, ducts, pipes, heat loss, preliminary structural sizing.

### Documents, PDF and scans

- DOCX and XLSX without MS Office: creation, editing, version comparison, live formulas.
- Tables and title blocks extracted from PDF with rows and columns preserved.
- Redline-Diff between two PDF revisions, and conversion of vector PDFs, scanned PDFs and raster images (PNG/JPG/TIFF) to DXF.
- Volume assembly with a title page, contents and continuous page numbering.
- Specification reconciliation across DWG, Excel, Word and PDF.

### Drafting standards

The `RU_GOST`, `ISO_5457`, `ASME_Y14` and `UNIVERSAL` profiles define sheet formats, title blocks and drafting rules.

## Control over changes

- **📝 План (PlanStaging).** New files and edits are prepared as drafts. You see a before/after view and approve or reject the plan.
- **✋ Подтв. (Confirm).** The app asks before every change.
- **⚡ Автономно (Autonomous).** Changes are saved immediately.

The latest file changes can be rolled back with one button. Results appear in the preview pane next to the chat: DWG, PDF and 3D refresh in place, and you can select an area of a drawing and send it to the AI.

## Data and security

- The DLP shield reversibly masks organisations, people, requisites and your own terms before anything is sent to a model.
- The provider policy allows all models, local and Russian ones only, or local ones only.
- `AiEngineer.cmd --local-pilot` runs reconciliation without network access.
- On Windows, API keys are encrypted with DPAPI.

## Supported models

| Connection | Options |
|---|---|
| Cloud API | OpenRouter, OpenAI, Anthropic Claude (including extended thinking), Google Gemini, DeepSeek, GigaChat, YandexGPT, any OpenAI-compatible gateway |
| Local | Ollama, vLLM, LM Studio |
| Subscription CLI | Claude Code, OpenAI Codex, Gemini CLI, with image input |
| External environment | any MCP client through `AiCoreCheck --mcp` |

### MCP

```powershell
.\AiCoreCheck.cmd --mcp --workspace "C:\Projects\Workshop" --mode plan
```

Modes: `readonly` (default), `plan` and `autonomous`. Reading and writing are limited to the folders you list. A client configuration looks like this:

```json
{
  "mcpServers": {
    "engicore": {
      "command": "C:\\Tools\\AiCoreCheck\\bin\\AiCoreCheck.exe",
      "args": ["--mcp", "--workspace", "C:\\Projects\\Workshop", "--mode", "plan", "--standards-profile", "ISO_5457"]
    }
  }
}
```

## Demo projects

| Folder | Topic |
|---|---|
| [house_2f_pilot](examples/house_2f_pilot/README.md) | two-storey house: architecture, structure, building services, IFC4, bill of quantities, report, PDF album |
| [mech_reducer_eskd_iso](examples/mech_reducer_eskd_iso/README.md) | drive unit: shaft and bolts, 3D, ESKD and ISO drawing, parts list |
| [mep_power_and_hvac](examples/mep_power_and_hvac/README.md) | workshop: distribution board, short-circuit currents, ducts, DWG diagram, Excel calculation |

Each folder contains ready-to-use prompts in Russian.

## Embedding in a PDM/DMS

Add the SDK with one line in qmake, or with `find_package` in CMake:

```qmake
AICORE_SDK_DIR = C:/SDK/AiCoreSDK-1.0.0
include($$AICORE_SDK_DIR/aicore_sdk.pri)
```

```cmake
find_package(AiCore CONFIG REQUIRED)
target_link_libraries(my_dms PRIVATE AiCore::Core AiCore::Ui)
```

The host implements `IAiHostBridge` for document cards and revisions, and `IAiToolProvider` for its own tools. The steps are described in the [SDK guide](docs/SDK_DMS_INTEGRATION_GUIDE.md), and a working sample is in [examples/sdk_dms_host_sample](examples/sdk_dms_host_sample).

## Architecture

```mermaid
flowchart TB
    App["AiEngineer<br/>app/"] --> Ui["AiCoreUi<br/>src/ui"]
    Dms["Customer PDM/DMS"] --> Ui
    Cli["AiCoreCheck<br/>cli/"] --> Core
    Ide["Claude Desktop, Cursor, VS Code"] -- MCP --> Cli
    Ui --> Core["AiCore<br/>src/core, C++20 and Qt 6"]
    Core -- JSON --> Dwg["AiDwgCore<br/>dwg_core, C#"]
    Core --> Llm["AI models"]
    Dms -. "IAiHostBridge, IAiToolProvider" .-> Core
```

| Directory | Contents |
|---|---|
| `src/core` | `AiCore`: agent, tools, documents, calculations, 3D, security. No Qt Widgets |
| `src/ui` | `AiCoreUi`: chat, plan review, CAD studio, 3D viewer |
| `app`, `cli` | `AiEngineer` and `AiCoreCheck` |
| `dwg_core` | `AiDwgCore`, a separate process: .NET Framework 4.8 in the Windows archives, .NET 8 on Linux |
| `tests` | QTest suites with synthetic data |

## Building from source

### Windows

Visual Studio 2022 (MSVC x64), Qt 6.10.1 with Qt PDF, CMake, .NET Framework 4.8 Developer Pack.

```powershell
msbuild dwg_core\AiDwgCore.csproj /restore /t:Build /p:Configuration=Release /p:Platform=x64 /p:TargetFrameworks=net48
cmake -S . -B build_cmake -DCMAKE_PREFIX_PATH="C:/Qt/6.10.1/msvc2022_64"
cmake --build build_cmake --config Release --parallel
.\run_ai_engineer.cmd
```

Full verification: `powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\verify.ps1 -Mode All`.

### Linux

Ubuntu 24.04, Qt 6 with Qt PDF, .NET 8 SDK, CMake and Ninja. The package list is in the "Install Linux Qt6 & font dependencies" step of [release.yml](.github/workflows/release.yml).

```bash
bash ./tools/verify_linux.sh --all
```

The script builds `AiDwgCore` and the C++ code in `build_linux` and runs every test. The prebuilt Linux archive contains the CLI and MCP server only.

CMake options: `AICORE_BUILD_UI`, `AICORE_BUILD_APP`, `AICORE_BUILD_CLI`, `AICORE_BUILD_TESTS`, `AICORE_BUILD_SHARED`. All are on by default.

## Limitations of version 1.0

- Drawings and calculations are generated automatically. An engineer must review them before issue.
- The `AiEngineer` desktop application is packaged for 64-bit Windows; prebuilt Linux packages ship the `AiCoreCheck` CLI, MCP server and headless `AiCore` library.

## Documentation

[User guide](docs/USER_QUICKSTART.md) · [SDK guide](docs/SDK_DMS_INTEGRATION_GUIDE.md) · [CLI contract](docs/CLI_CHECK_CONTRACT.md) · [Verification and CI](docs/VERIFICATION_AND_CI.md) · [Third-party licences](docs/THIRD_PARTY_LICENSES.md) · [Contributors](AGENTS.md). These documents are in Russian.
