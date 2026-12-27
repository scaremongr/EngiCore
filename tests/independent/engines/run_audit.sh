#!/usr/bin/env bash
# Build and run one audit binary: run_audit.sh <Name> [QTest args...]   (Name = part after tst_Audit)
# Uses the shared, read-only AiCore build in $AUDIT_HOME (default ~/engicore-audit).
set -euo pipefail
NAME="$1"; shift
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HOME_DIR="${AUDIT_HOME:-$HOME/engicore-audit}"
B="${AUDIT_OUT:-$HOME/engicore-audit-tests}/$NAME"
LIB="$(find "$HOME_DIR/build" -name 'libAiCore.so' | head -1)"
mkdir -p "${AUDIT_OUT:-$HOME/engicore-audit-tests}"
cmake -S "$HERE" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release -DAICORE_SRC="$HOME_DIR/src" -DAICORE_LIB="$LIB" -DAUDIT_ONLY="$NAME" >"$B.cmake.log" 2>&1 || { tail -20 "$B.cmake.log"; exit 1; }
ninja -C "$B" -j 2 | tail -25
export QT_QPA_PLATFORM=offscreen
timeout "${AUDIT_TIMEOUT:-120}" "$B/tst_Audit$NAME" "$@"
