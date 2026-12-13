#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
RUNNER="${REPO_DIR}/build/ps2xRuntime/ps2EntryRunner"
ELF="${SOCOM_ELF:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca/socom_ca_merged.elf}"
CD_ROOT="${PS2X_CD_ROOT:-$HOME/.cache/socom-ca-disc}"
CD_IMAGE="${PS2X_CD_IMAGE:-$HOME/Downloads/socom-ca.iso}"
BOOT_TIMEOUT="${BOOT_TIMEOUT:-25}"
LOG_FILE="/tmp/socom_boot_regression.log"

if [[ ! -x "$RUNNER" ]]; then
    echo "FAIL: runner not found or not executable: $RUNNER"
    exit 1
fi
if [[ ! -f "$ELF" ]]; then
    echo "FAIL: ELF not found: $ELF"
    exit 1
fi
if [[ ! -d "$CD_ROOT" ]]; then
    echo "FAIL: PS2X_CD_ROOT directory not found: $CD_ROOT"
    exit 1
fi
if [[ ! -f "$CD_IMAGE" ]]; then
    echo "FAIL: PS2X_CD_IMAGE file not found: $CD_IMAGE"
    exit 1
fi

cd "$REPO_DIR"
rm -f imgui.ini ps2_log.txt "$LOG_FILE"

set +e
env DISPLAY="${DISPLAY:-:0}" \
    PS2X_DISABLE_DEBUG_UI=1 \
    PS2X_PROBE_S0=1 \
    PS2X_BIND_ANY=1 \
    PS2X_CD_ROOT="$CD_ROOT" \
    PS2X_CD_IMAGE="$CD_IMAGE" \
    PS2X_PAD_AUTOCROSS=continue \
    timeout "$BOOT_TIMEOUT" "$RUNNER" "$ELF" 2>&1 | grep --line-buffered -av "Marked code at" > "$LOG_FILE"
RUN_RC=${PIPESTATUS[0]}
set -e

if [[ $RUN_RC -ne 0 && $RUN_RC -ne 124 ]]; then
    echo "FAIL: ps2EntryRunner exited unexpectedly with code $RUN_RC (see $LOG_FILE)"
    exit 1
fi

FAILURES=0

check_pattern() {
    local label="$1"
    local pattern="$2"
    if grep -qE "$pattern" "$LOG_FILE"; then
        echo "PASS: $label"
    else
        echo "FAIL: $label (pattern not found: $pattern)"
        FAILURES=$((FAILURES + 1))
    fi
}

check_pattern "UDNL reboot (16 kernel modules)" "UDNL accepted.*16 kernel modules marked loaded"
check_pattern "GS CRT initialized (PS2 GsSetCrt)" "PS2 GsSetCrt:"
check_pattern "Loader jumped to engine (0x1833f8)" "\\[main\\] ENGINE JUMP at 1833f8"
check_pattern "Engine running (activeThreads=5, gif>0)" "activeThreads=5.*gif=[1-9]"

MISSING_COUNT=$(grep -c "\\[guest-branch:missing-target\\]" "$LOG_FILE" || true)
if [[ "$MISSING_COUNT" -eq 0 ]]; then
    echo "PASS: Zero [guest-branch:missing-target] errors"
else
    echo "FAIL: Found $MISSING_COUNT [guest-branch:missing-target] errors"
    FAILURES=$((FAILURES + 1))
fi

if [[ "$FAILURES" -ne 0 ]]; then
    echo "Boot regression FAILED ($FAILURES check(s) failed). Log: $LOG_FILE"
    exit 1
fi

echo "All 5 SOCOM CA boot regression checks PASSED. Log: $LOG_FILE"
