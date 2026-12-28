#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build_linux"
HEADLESS_BUILD_DIR="$ROOT/build_linux_headless"
LOGS="$ROOT/artifacts/verify"
MODE="fast"
NO_CAD=0
NO_CTEST=0
CLEAN=0
RUN_HEADLESS=0
RUN_SDK_SAMPLE=0
TARGETS=()
TESTS=()
AUDITS=()

usage() {
    cat <<'EOF'
Usage: tools/verify_linux.sh [options]

Options:
  --fast                 Incremental build + parity + CAD self-test + selected tests (default)
  --cad                  Parity check + dwg_core (net8.0) build & self-test only
  --all                  Parity + CAD self-test + full CMake build + all QTest + smoke + ctest
  --headless             Also configure, build, and test AiCore headless (AICORE_BUILD_UI=OFF)
  --audit [Name]         Run the independent audits (tests/independent) on the existing build_linux, all or one (repeatable)
  --sdk-sample           Install SDK to temp prefix and build+run examples/sdk_dms_host_sample out-of-tree
  --target <name>        CMake target to build in --fast mode (repeatable)
  --test <Bin[:Slot]>    QTest binary (and optional slot) to run in --fast mode (repeatable)
  --no-cad               Skip dwg_core build/self-test in --fast mode
  --no-ctest             Skip duplicate ctest pass after all QTest binaries already passed
  --clean                Remove build directory before configuring
  -h, --help             Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --fast) MODE="fast"; shift ;;
        --cad) MODE="cad"; shift ;;
        --all) MODE="all"; shift ;;
        --headless) RUN_HEADLESS=1; shift ;;
        --audit) MODE="audit"; shift; if [[ $# -gt 0 && "$1" != -* ]]; then AUDITS+=("$1"); shift; fi ;;
        --sdk-sample) RUN_SDK_SAMPLE=1; shift ;;
        --target) TARGETS+=("$2"); shift 2 ;;
        --test) TESTS+=("$2"); shift 2 ;;
        --no-cad) NO_CAD=1; shift ;;
        --no-ctest) NO_CTEST=1; shift ;;
        --clean) CLEAN=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

mkdir -p "$LOGS"

check_build_parity() {
    echo "==> Checking CMakeLists.txt vs qmake .pri source parity..."
    python3 - "$ROOT" <<'PY'
import os, re, sys

root = sys.argv[1]
def read(rel):
    with open(os.path.join(root, rel), "r", encoding="utf-8") as f:
        return f.read()

def parse_cmake(text, var):
    m = re.search(rf"set\s*\(\s*{re.escape(var)}\b([^)]*)\)", text, re.S)
    if not m:
        raise SystemExit(f"ERROR: Could not find CMake variable {var}")
    return set(re.findall(r"\bsrc/[^\s#)]+", m.group(1)))

def parse_pri(text, var, prefix):
    m = re.search(rf"\b{re.escape(var)}\s*\+=\s*(.*?)(?:\r?\n\r?\n|\r?\n[A-Z_]+\s*\+=|\r?\nwin32|\Z)", text, re.S)
    if not m:
        raise SystemExit(f"ERROR: Could not find qmake variable {var}")
    return {prefix + x for x in re.findall(r"\$\$PWD/([^\s\\]+)", m.group(1))}

cmake = read("CMakeLists.txt")
core_pri = read("src/core/AiCore.pri")
ui_pri = read("src/ui/AiCoreUi.pri")

pairs = [
    ("AICORE_CORE_HEADERS", core_pri, "HEADERS", "src/core/"),
    ("AICORE_CORE_SOURCES", core_pri, "SOURCES", "src/core/"),
    ("AICORE_UI_HEADERS",   ui_pri,   "HEADERS", "src/ui/"),
    ("AICORE_UI_SOURCES",   ui_pri,   "SOURCES", "src/ui/"),
]

ok = True
for cm_var, pri_txt, pri_var, prefix in pairs:
    cm_set = parse_cmake(cmake, cm_var)
    pr_set = parse_pri(pri_txt, pri_var, prefix)
    missing_in_cm = sorted(pr_set - cm_set)
    missing_in_pr = sorted(cm_set - pr_set)
    missing_disk = sorted(p for p in (cm_set | pr_set) if not os.path.exists(os.path.join(root, p)))
    if missing_in_cm or missing_in_pr or missing_disk:
        ok = False
        print(f"PARITY ERROR [{cm_var} vs {pri_var}]:", file=sys.stderr)
        if missing_in_cm:
            print("  Missing in CMakeLists.txt:", ", ".join(missing_in_cm), file=sys.stderr)
        if missing_in_pr:
            print("  Missing in .pri:", ", ".join(missing_in_pr), file=sys.stderr)
        if missing_disk:
            print("  Missing on disk:", ", ".join(missing_disk), file=sys.stderr)
if not ok:
    sys.exit(1)
print("    OK: CMakeLists.txt and .pri source lists match and all files exist.")
PY
}

ensure_linux_deps() {
    local need_install=0
    if ! find /usr/lib /usr/share -name 'Qt6Config.cmake' -print -quit 2>/dev/null | grep -q .; then
        need_install=1
    fi
    if ! find /usr/lib /usr/share -name 'Qt6PdfConfig.cmake' -print -quit 2>/dev/null | grep -q .; then
        need_install=1
    fi
    if ! dpkg -s libqt6sql6-sqlite >/dev/null 2>&1; then
        need_install=1
    fi
    if ! command -v jq >/dev/null 2>&1; then
        need_install=1
    fi
    if [[ "$need_install" -eq 1 ]] && command -v apt-get >/dev/null 2>&1; then
        echo "==> Installing missing Qt6 / font / jq dependencies..."
        sudo DEBIAN_FRONTEND=noninteractive apt-get update -qq
        sudo DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
            qt6-base-dev qt6-pdf-dev libqt6sql6-sqlite libfontconfig1 fonts-liberation fonts-dejavu-core jq
    fi
}

build_and_test_cad() {
    echo "==> Building dwg_core (net8.0)..."
    dotnet build "$ROOT/dwg_core/AiDwgCore.csproj" -c Release -f net8.0 -p:Platform=x64 -p:TargetFrameworks=net8.0 -p:AiDwgCoreDeployDir= -v minimal --nologo
    local dwg_bin="$ROOT/dwg_core/bin/Release/net8.0/AiDwgCore"
    local dwg_out="$LOGS/dwg_linux"
    local dwg_json="$LOGS/dwg_linux.json"
    mkdir -p "$dwg_out"
    echo "==> Running AiDwgCore --self-test..."
    if ! "$dwg_bin" --self-test --out-dir "$dwg_out" > "$dwg_json"; then
        cat "$dwg_json" || true
        exit 1
    fi
    jq -e '.ok == true and .result.all_passed == true and (.result.tests_passed_count >= 109)' "$dwg_json" >/dev/null
    local count
    count="$(jq -r '.result.tests_passed_count' "$dwg_json")"
    echo "    OK: CAD self-test passed ($count groups)."
}

configure_cmake() {
    local bdir="$1"
    local ui="$2"
    if [[ "$CLEAN" -eq 1 && -d "$bdir" ]]; then
        rm -rf "$bdir"
    fi
    local gen_args=()
    if command -v ninja >/dev/null 2>&1; then
        gen_args=(-G Ninja)
    fi
    if [[ ! -f "$bdir/CMakeCache.txt" ]]; then
        echo "==> Configuring $bdir (AICORE_BUILD_UI=$ui)..."
        cmake -S "$ROOT" -B "$bdir" "${gen_args[@]}" \
            -DCMAKE_BUILD_TYPE=Release \
            -DAICORE_BUILD_UI="$ui" \
            -DAICORE_BUILD_APP="$ui" \
            -DAICORE_BUILD_TESTS=ON \
            -DAICORE_BUILD_SHARED=ON
    fi
}

run_qtest_binary() {
    local bdir="$1"
    local spec="$2"
    local bin_name="${spec%%:*}"
    local slot=""
    if [[ "$spec" == *:* ]]; then
        slot="${spec#*:}"
    fi
    local exe="$bdir/bin/$bin_name"
    if [[ ! -x "$exe" ]]; then
        echo "ERROR: Test binary not found: $exe" >&2
        exit 1
    fi
    local log_name="$bin_name"
    if [[ -n "$slot" ]]; then
        log_name="${bin_name}_${slot}"
    fi
    local log_path="$LOGS/${log_name}_linux.txt"
    echo "==> Running $bin_name${slot:+ $slot}..."
    local args=()
    if [[ -n "$slot" ]]; then
        args+=("$slot")
    fi
    args+=(-o "$log_path,txt")
    local status=0
    "$exe" "${args[@]}" || status=$?
    cat "$log_path" || true
    if [[ "$status" -ne 0 ]]; then
        echo "ERROR: $bin_name exited with code $status" >&2
        exit "$status"
    fi
    python3 - "$log_path" <<'PY'
import re, sys
path = sys.argv[1]
txt = open(path, "r", encoding="utf-8", errors="replace").read()
m = re.search(r"^Totals:\s+(\d+)\s+passed,\s+(\d+)\s+failed,\s+(\d+)\s+skipped,\s+(\d+)\s+blacklisted,\s+(\d+)ms", txt, re.M)
if not m:
    raise SystemExit(f"ERROR: Missing QTest Totals in {path}")
passed, failed, skipped, blacklisted = map(int, m.groups()[:4])
if failed > 0 or re.search(r"^(FAIL!|BFAIL|XFAIL)\s*:", txt, re.M):
    raise SystemExit(f"ERROR: QTest failures detected in {path} (failed={failed})")
if skipped > 0 or re.search(r"^SKIP\s*:", txt, re.M):
    raise SystemExit(f"ERROR: Skipped QTest cases detected in {path} (skipped={skipped})")
print(f"    OK: {passed} passed, {failed} failed, {skipped} skipped.")
PY
}

setup_test_env() {
    local bdir="$1"
    if [[ -z "${XDG_RUNTIME_DIR:-}" ]]; then
        export XDG_RUNTIME_DIR="/tmp/runtime-$(id -u)"
    fi
    mkdir -p "$XDG_RUNTIME_DIR"
    chmod 700 "$XDG_RUNTIME_DIR" 2>/dev/null || true
    export QT_QPA_PLATFORM=offscreen
    export QT_ASSUME_STDERR_HAS_CONSOLE=1
    export QTEST_FUNCTION_TIMEOUT=600000
    export AICORE_DWG_CORE="$ROOT/dwg_core/bin/Release/net8.0/AiDwgCore"
    export AICORE_VERIFY_DWG_DIR="$LOGS/dwg_linux"
    export AICORE_REQUIRE_DWG_FIXTURES=1
    export AICORE_TEST_FIXTURES_DIR="$ROOT/tests/fixtures"
    export AICORE_CONTRACTS_DIR="$ROOT/contracts"
    export LD_LIBRARY_PATH="$bdir/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
}

check_build_parity

if [[ "$MODE" == "cad" ]]; then
    build_and_test_cad
    exit 0
fi

# The expected values of these audits come from standards, hand calculation and other programs, see docs/audit/README.md.
if [[ "$MODE" == "audit" ]]; then
    if [[ ${#AUDITS[@]} -eq 0 ]]; then
        for f in "$ROOT"/tests/independent/engines/tst_Audit*.cpp; do
            n="$(basename "$f" .cpp)"
            AUDITS+=("${n#tst_Audit}")
        done
    fi
    # The audits open the program and its chats: they must not see the data of the person who runs them.
    AUDIT_DATA="$(mktemp -d "${TMPDIR:-/tmp}/aicore_audit_XXXXXX")"
    trap 'rm -rf "$AUDIT_DATA"' EXIT
    export XDG_CONFIG_HOME="$AUDIT_DATA/config" XDG_DATA_HOME="$AUDIT_DATA/data" XDG_CACHE_HOME="$AUDIT_DATA/cache"
    mkdir -p "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME"
    export AICORE_DWG_CORE="${AICORE_DWG_CORE:-$ROOT/dwg_core/bin/Release/net8.0/AiDwgCore}"
    export AUDIT_OUT="${AUDIT_OUT:-$ROOT/build_linux/audit}" AUDIT_TIMEOUT="${AUDIT_TIMEOUT:-2400}"
    [[ -x "$AICORE_DWG_CORE" ]] || { echo "ERROR: $AICORE_DWG_CORE not found, run --cad first" >&2; exit 2; }
    bad=()
    for n in "${AUDITS[@]}"; do
        log="$LOGS/audit_${n}_linux.txt"
        status=0
        bash "$ROOT/tests/independent/engines/run_audit.sh" "$n" -maxwarnings 0 >"$log" 2>&1 || status=$?
        totals="$(grep -a '^Totals:' "$log" | tail -1 || true)"
        echo "    $n: ${totals:-no totals, exit code $status}"
        if [[ "$status" -ne 0 || -z "$totals" ]]; then
            if [[ -n "$totals" ]]; then grep -a '^FAIL!' "$log" | head -20 || true; else tail -5 "$log"; fi
            bad+=("$n")
        fi
    done
    if [[ ${#bad[@]} -gt 0 ]]; then
        echo "ERROR: independent audits failed: ${bad[*]} (logs in $LOGS)" >&2
        exit 1
    fi
    echo "==> Independent audits PASSED."
    exit 0
fi

ensure_linux_deps

if [[ "$NO_CAD" -eq 0 ]]; then
    build_and_test_cad
fi

JOBS="$(nproc 2>/dev/null || echo 4)"

verify_sdk_sample() {
    local bdir="$1"
    local tmp_root
    tmp_root="$(mktemp -d "${TMPDIR:-/tmp}/aicore_sdk_sample_XXXXXX")"
    trap "rm -rf '$tmp_root'" RETURN
    local sdk_prefix="$tmp_root/sdk"
    local sample_build="$tmp_root/sample_build"
    local gen_args=()
    if command -v ninja >/dev/null 2>&1; then
        gen_args=(-G Ninja)
    fi

    echo "==> Installing AiCore SDK to $sdk_prefix..."
    cmake --install "$bdir" --prefix "$sdk_prefix" >/dev/null

    echo "==> Configuring out-of-tree examples/sdk_dms_host_sample..."
    cmake -S "$ROOT/examples/sdk_dms_host_sample" -B "$sample_build" "${gen_args[@]}" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_PREFIX_PATH="$sdk_prefix"
    cmake --build "$sample_build" --parallel "$JOBS"

    echo "==> Running out-of-tree SdkDmsHostSample..."
    local dwg_bin="$ROOT/dwg_core/bin/Release/net8.0/AiDwgCore"
    env QT_QPA_PLATFORM=offscreen \
        LD_LIBRARY_PATH="$sdk_prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
        "$sample_build/SdkDmsHostSample" --sdk-root "$sdk_prefix" --dwg-core "$dwg_bin"
    echo "    OK: Out-of-tree SdkDmsHostSample passed."
}

if [[ "$MODE" == "fast" ]]; then
    configure_cmake "$BUILD_DIR" ON
    if [[ ${#TARGETS[@]} -eq 0 ]]; then
        TARGETS=(AiCore AiCoreUi AiCoreWave4Tests)
    fi
    echo "==> Building target(s): ${TARGETS[*]}..."
    cmake --build "$BUILD_DIR" --target "${TARGETS[@]}" --parallel "$JOBS"
    setup_test_env "$BUILD_DIR"
    if [[ ${#TESTS[@]} -eq 0 ]]; then
        TESTS=(AiCoreWave4Tests)
    fi
    for t in "${TESTS[@]}"; do
        run_qtest_binary "$BUILD_DIR" "$t"
    done
    if [[ "$RUN_SDK_SAMPLE" -eq 1 ]]; then
        verify_sdk_sample "$BUILD_DIR"
    fi
    echo "==> Linux fast verification PASSED."
    exit 0
fi

# --all mode
configure_cmake "$BUILD_DIR" ON
echo "==> Building full desktop configuration ($BUILD_DIR)..."
cmake --build "$BUILD_DIR" --parallel "$JOBS"

setup_test_env "$BUILD_DIR"

ALL_BINS=(
    AiCoreTests
    AiCoreContractTests
    AiCoreAgentTests
    AiCoreLlmTransportTests
    AiCoreSecurityTests
    AiCoreIntlTests
    AiCoreEngTests
    AiCoreTwinTests
    AiCoreWave3Tests
    AiCoreSdkTests
    AiCoreWave4Tests
    AiCoreUiTests
    AiCoreWorkbenchTests
)
if [[ -f "$ROOT/tests/tst_W1Office.cpp" ]]; then
    ALL_BINS+=(AiCoreW1OfficeTests)
fi
ALL_BINS+=(AiCorePdfExcelTests AiCoreScanCadTests AiCoreV101Tests AiCoreSystemSolversTests AiCoreProjectGraphTests)

for bin in "${ALL_BINS[@]}"; do
    run_qtest_binary "$BUILD_DIR" "$bin"
done

echo "==> Running AiEngineer --local-pilot --smoke-test..."
"$BUILD_DIR/bin/AiEngineer" --local-pilot --smoke-test

verify_sdk_sample "$BUILD_DIR"

if [[ "$NO_CTEST" -eq 0 ]]; then
    echo "==> Running ctest ($BUILD_DIR)..."
    ctest --test-dir "$BUILD_DIR" --no-tests=error --timeout 900 --output-on-failure
fi

if [[ "$RUN_HEADLESS" -eq 1 ]]; then
    configure_cmake "$HEADLESS_BUILD_DIR" OFF
    echo "==> Building headless configuration ($HEADLESS_BUILD_DIR)..."
    cmake --build "$HEADLESS_BUILD_DIR" --parallel "$JOBS"
    setup_test_env "$HEADLESS_BUILD_DIR"
    for bin in AiCoreWave3Tests AiCoreWave4Tests AiCoreSdkTests AiCoreAgentTests AiCoreLlmTransportTests AiCorePdfExcelTests AiCoreScanCadTests AiCoreV101Tests AiCoreSystemSolversTests AiCoreProjectGraphTests AiCoreEngTests AiCoreTwinTests; do
        run_qtest_binary "$HEADLESS_BUILD_DIR" "$bin"
    done
    if [[ "$NO_CTEST" -eq 0 ]]; then
        echo "==> Running ctest ($HEADLESS_BUILD_DIR)..."
        ctest --test-dir "$HEADLESS_BUILD_DIR" --no-tests=error --timeout 900 --output-on-failure
    fi
fi

echo "==> Linux FULL verification PASSED (0 failed, 0 skipped)."
