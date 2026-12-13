#!/usr/bin/env bash
# Records the VU microprograms and a training savestate from one play session.
# Usage: SOCOM_ISO=disc.iso scripts/record_socom.sh   (then scripts/optimize_socom.sh)
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${SOCOM_WORK:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca}"
BUILD="${SOCOM_BUILD:-$REPO/build/socom_cmake}"
CAPTURES="${SOCOM_CAPTURES:-$WORK/captures}"
CD_ROOT="${SOCOM_CD_ROOT:-$WORK/disc}"
RUNNER="$BUILD/ps2xRuntime/ps2EntryRunner"

die() { echo "error: $*" >&2; exit 1; }

[ -x "$RUNNER" ] || die "runner '$RUNNER' not found; run scripts/build_socom.sh first"
[ -f "$WORK/socom_ca_merged.elf" ] || die "ELF '$WORK/socom_ca_merged.elf' not found; run scripts/build_socom.sh"
[ -n "${SOCOM_ISO:-}" ] && [ -f "$SOCOM_ISO" ] || die "SOCOM_ISO='${SOCOM_ISO:-}' is not a file"
[ -d "$CD_ROOT" ] || die "extracted disc '$CD_ROOT' not found; run scripts/play_socom.sh once"

run_game() { # extra env pairs...; runs in WORK so imgui.ini stays out of the repo
    (cd "$WORK" && env PS2X_BIND_ANY=1 PS2X_PROBE_S0=1 PS2X_DISABLE_DEBUG_UI=1 PS2X_GS_BACKEND=gl PS2X_PC_CONTROLS=1 \
        PS2X_CD_ROOT="$CD_ROOT" PS2X_CD_IMAGE="$SOCOM_ISO" "$@" \
        "$RUNNER" "$WORK/socom_ca_merged.elf")
}

mkdir -p "$CAPTURES/vu1_progs" "$CAPTURES/vu0_progs"
cat <<MSG
Round 1 of 2 (VU1). The game is slow in this round; that is expected.
  1. Go through the menus into a mission; walk and shoot for 2 to 3 minutes.
  2. In the middle of a firefight, press F1 (saves the training savestate).
  3. Close the window normally (do not kill the process).
MSG
run_game PS2X_VU1_DUMP_PROGS=1 PS2X_VU1_PROGS_DIR="$CAPTURES/vu1_progs" \
    PS2X_STATE_FILE="$CAPTURES/training.ps2state"
[ -f "$CAPTURES/training.ps2state" ] || die "no '$CAPTURES/training.ps2state'; did you press F1 in the mission?"
[ -f "$CAPTURES/vu1_progs/inventory.json" ] || die "no VU1 inventory.json; close the window normally"

echo "Round 2 of 2 (VU0): the savestate loads by itself; wait 1 minute and close the window."
run_game PS2X_VU0_DUMP_PROGS=1 PS2X_VU1_PROGS_DIR="$CAPTURES/vu0_progs" \
    PS2X_LOAD_STATE="$CAPTURES/training.ps2state"
[ -f "$CAPTURES/vu0_progs/inventory.json" ] || die "no VU0 inventory.json; close the window normally"
echo "recorded in $CAPTURES. Next: SOCOM_ISO=$SOCOM_ISO scripts/optimize_socom.sh"
