#!/usr/bin/env bash
# Run the built runner with the user's disc. Usage: SOCOM_ISO=disc.iso scripts/play_socom.sh
# Game saves go to $SOCOM_WORK/memcard0.ps2 (an emulated 8 MB card).
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${SOCOM_WORK:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca}"
BUILD="${SOCOM_BUILD:-$REPO/build/socom_cmake}"
CD_ROOT="${SOCOM_CD_ROOT:-$WORK/disc}"
RUNNER="$BUILD/ps2xRuntime/ps2EntryRunner"
FAST_RUNNER="$WORK/fast/ps2EntryRunner_use"

die() { echo "error: $*" >&2; exit 1; }

[ -x "$RUNNER" ] || die "runner '$RUNNER' not found; run scripts/build_socom.sh first"
[ -f "$WORK/socom_ca_merged.elf" ] || die "ELF '$WORK/socom_ca_merged.elf' not found; run scripts/build_socom.sh"
[ -n "${SOCOM_ISO:-}" ] && [ -f "$SOCOM_ISO" ] || die "SOCOM_ISO='${SOCOM_ISO:-}' is not a file; expected the path to your disc image"

if [ ! -d "$CD_ROOT" ]; then
    mkdir -p "$CD_ROOT"
    bsdtar -xf "$SOCOM_ISO" -C "$CD_ROOT"
fi

# The runner writes imgui.ini and ps2_log.txt here; keep them out of the repo.
cd "$WORK"
# The upstream ImGui panel stays off: it costs CPU and takes keyboard focus.
# SOCOM_DEBUG_UI=1 brings it back (F1 toggles it).
# PS2X_PROBE_S0 is required: besides logging, it installs the overlay stubs the
# boot hangs without (ps2_runtime.cpp, PS2X_PROBE_S0 block).
if [ "${SOCOM_DEBUG_UI:-0}" != "1" ]; then export PS2X_DISABLE_DEBUG_UI=1; fi
# scripts/optimize_socom.sh makes a PGO runner; without it the plain build is
# used, which already has the vector units compiled.
# shellcheck source=../tools/pgo/socom_speed_env.sh
source "$REPO/tools/pgo/socom_speed_env.sh"
SPEED_ENV=("${SOCOM_SPEED_ENV[@]}" PS2X_VU1_NATIVE=1 PS2X_VU1_GPU_CLIP=1)
[ ! -x "$FAST_RUNNER" ] || RUNNER="$FAST_RUNNER"
# Vertices on the GPU: opt-in until the picture is checked in more scenes.
if [ "${SOCOM_GPU:-0}" = "1" ]; then SPEED_ENV+=(PS2X_VU1_GPU_VERTICES=1 PS2X_VU1_GPU_PASSES=1); fi
# 60 is a test mode: some animations speed up with it.
[ -z "${SOCOM_FPS:-}" ] || export PS2X_TARGET_FPS="$SOCOM_FPS"
# PC keyboard and mouse; SOCOM_PC=0 returns to the PS2 pad layout.
# SOCOM_SIGHT is the mouse aim: counts per frame for full stick, higher = slower.
[[ "${SOCOM_SIGHT:-3}" =~ ^[1-9][0-9]*$ ]] || die "SOCOM_SIGHT='$SOCOM_SIGHT' is invalid; expected a whole number, 1 or more"
if [ "${SOCOM_PC:-1}" != "0" ]; then
    export PS2X_PC_CONTROLS=1 PS2X_PACE_METER=1 PS2X_MOUSE_AIM="${SOCOM_SIGHT:-${PS2X_MOUSE_AIM:-3}}"
    export PS2X_ADS_SENS="${PS2X_ADS_SENS:-0.50}"
    if [ "${SOCOM_SIGHT_MOD:-0}" = "1" ]; then
        export PS2X_CAMERA_SHOULDER="${PS2X_CAMERA_SHOULDER:-right}"
    else
        export PS2X_CAMERA_SHOULDER="${PS2X_CAMERA_SHOULDER:-center}"
    fi
    export PS2X_CAMERA_OFFSET="${PS2X_CAMERA_OFFSET:-8}"
fi
[ "${SOCOM_VOICE:-0}" != "1" ] || export PS2X_VOICE_MODE=psvr
# Full HD (scale 3) and 16:9 by default; every variable can be overridden.
export PS2X_GS_BACKEND="${PS2X_GS_BACKEND:-gl}" PS2X_GL_SCALE="${PS2X_GL_SCALE:-3}"
export PS2X_GL_ANISO="${PS2X_GL_ANISO:-16}" PS2X_GL_POST="${PS2X_GL_POST:-cas}"
export PS2X_WIDESCREEN="${PS2X_WIDESCREEN:-1}"
# Memory card in slot 1; created empty, the game asks to format it.
export PS2X_MC_IMAGE="${PS2X_MC_IMAGE:-$WORK/memcard0.ps2}"
# HD textures stay in $WORK: they are derived from the game.
# SOCOM_HD_DUMP=1 dumps textures during play; run scripts/textures_socom.sh
# manually afterwards to enlarge them 4x (never runs automatically on exit).
if [ "${SOCOM_HD_DUMP:-0}" = "1" ]; then
    export PS2X_TEX_DUMP_DIR="$WORK/tex_dump" PS2X_GS_BACKEND=gl
    mkdir -p "$WORK/tex_dump"
fi
if [ -d "$WORK/tex_hd_4x" ] && [ "${SOCOM_HD:-1}" != "0" ]; then
    export PS2X_TEX_REPLACE_DIR="${PS2X_TEX_REPLACE_DIR:-$WORK/tex_hd_4x}" PS2X_GS_BACKEND=gl
fi
exec env PS2X_BIND_ANY=1 PS2X_PROBE_S0=1 PS2X_CD_ROOT="$CD_ROOT" PS2X_CD_IMAGE="$SOCOM_ISO" "${SPEED_ENV[@]}" \
    "$RUNNER" "$WORK/socom_ca_merged.elf" "$@"
