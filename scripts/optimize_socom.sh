#!/usr/bin/env bash
# Builds the fast runner (VU1/VU0 AOT + PGO) on top of build_socom.sh's build.
# Needs captures from record_socom.sh. Usage: SOCOM_ISO=disc.iso scripts/optimize_socom.sh
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${SOCOM_WORK:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca}"
BUILD="${SOCOM_BUILD:-$REPO/build/socom_cmake}"
CAPTURES="${SOCOM_CAPTURES:-$WORK/captures}"

die() { echo "error: $*" >&2; exit 1; }

[ -f "$BUILD/ps2xRuntime/CMakeFiles/ps2EntryRunner.dir/link.txt" ] ||
    die "build '$BUILD' not found; run scripts/build_socom.sh first"
# shellcheck source=../tools/pgo/aot_sources.sh
source "$REPO/tools/pgo/aot_sources.sh"
ensure_vu_programs "$WORK/socom_ca_merged.elf" "$CAPTURES"
[ -f "$CAPTURES/training.ps2state" ] ||
    die "no '$CAPTURES/training.ps2state'; run scripts/record_socom.sh first (F1 in a mission)"
[ -n "${SOCOM_ISO:-}" ] && [ -f "$SOCOM_ISO" ] || die "SOCOM_ISO='${SOCOM_ISO:-}' is not a file"
command -v ninja >/dev/null || die "ninja not found; install the ninja package"

export SOCOM_ELF="$WORK/socom_ca_merged.elf" SOCOM_CD_ROOT="${SOCOM_CD_ROOT:-$WORK/disc}"
export SOCOM_STATE="$CAPTURES/training.ps2state"
export RUNNER_OBJECTS="$BUILD/ps2xRuntime" PGO_FRESH_OBJECTS=1 TRAIN_HEADLESS=1
export VU1_PROGS="$CAPTURES/vu1_progs" VU0_PROGS="$CAPTURES/vu0_progs"
export PGO_BUILD="$WORK/fast" AOT_INC="$WORK/aot/vu1_program.inc" VU0_INC="$WORK/aot/vu0_programs.inc"
export SOCOM_DEPS_DIR="${SOCOM_DEPS_DIR:-}"
[ -n "$SOCOM_DEPS_DIR" ] || export SOCOM_DEPS_DIR="$BUILD/_deps"

# shellcheck source=../tools/pgo/socom_speed_env.sh
source "$REPO/tools/pgo/socom_speed_env.sh"
export VU0_GENERATE_FLAGS="$SOCOM_VU0_GENERATE_FLAGS"
export VU1_GENERATE_FLAGS="$SOCOM_GENERATE_FLAGS" TRAIN_ENV="$SOCOM_TRAIN_ENV"
# Train the path that will be played.
[ "${SOCOM_GPU:-0}" != "1" ] ||
    TRAIN_ENV="$TRAIN_ENV PS2X_VU1_GPU_VERTICES=1 PS2X_VU1_GPU_PASSES=1"
# The instrumented runner is slow: a short training gathers a weak profile.
export TRAIN_SECONDS="${TRAIN_SECONDS:-180}" PYTHONDONTWRITEBYTECODE=1
mkdir -p "$WORK/aot"
"$REPO/tools/pgo/build_pgo_runner.sh"
echo "fast runner: $WORK/fast/ps2EntryRunner_use"
