#!/usr/bin/env bash
# Build and run one audit binary: run_audit.sh <Name> [QTest args...]   (Name = part after tst_Audit)
# Uses a ready AiCore build: $AUDIT_HOME with src and build inside, or by default this repository and its build_linux.
set -euo pipefail
NAME="$1"; shift
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
if [[ -n "${AUDIT_HOME:-}" ]]; then SRC="$AUDIT_HOME/src"; BUILD="$AUDIT_HOME/build"; else SRC="$ROOT"; BUILD="$ROOT/build_linux"; fi
B="${AUDIT_OUT:-$HOME/engicore-audit-tests}/$NAME"
LIB="$(find "$BUILD/" -name 'libAiCore.so' 2>/dev/null | head -1 || true)"
[[ -n "$LIB" ]] || { echo "No libAiCore.so in $BUILD: build AiCore first" >&2; exit 2; }
mkdir -p "${AUDIT_OUT:-$HOME/engicore-audit-tests}"
cmake -S "$HERE" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DAICORE_SRC="$SRC" -DAICORE_LIB="$LIB" -DAUDIT_ONLY="$NAME" >"$B.cmake.log" 2>&1 || { tail -20 "$B.cmake.log"; exit 1; }
ninja -C "$B" -j 2 | tail -25
export QT_QPA_PLATFORM=offscreen
timeout "${AUDIT_TIMEOUT:-120}" "$B/tst_Audit$NAME" "$@"
