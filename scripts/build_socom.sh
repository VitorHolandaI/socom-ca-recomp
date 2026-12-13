#!/usr/bin/env bash
# Build SOCOM CA from the user's own disc: merged ELF, recompile, runner.
# Usage: SOCOM_ISO=disc.iso SOCOM_SAVESTATE=state.p2s scripts/build_socom.sh [--recomp-only]
# Optional: SOCOM_WORK (data dir), SOCOM_BUILD, SOCOM_JOBS, SOCOM_DEPS_DIR.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${SOCOM_WORK:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca}"
BUILD="${SOCOM_BUILD:-$REPO/build/socom_cmake}"
JOBS="${SOCOM_JOBS:-$(nproc)}"
aot_args=()
RECIPE="$REPO/tools/socom_recipe"
CONF="$REPO/scripts/socom"

die() { echo "error: $*" >&2; exit 1; }

usage() {
    sed -n '2,4p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
    echo "Step by step: $REPO/README.md (How to build)"
}

check_inputs() {
    command -v python3 >/dev/null || die "python3 not found; install Python 3.14 or newer"
    python3 -c 'import sys; sys.exit(sys.version_info < (3, 14))' \
        || die "python3 $(python3 -V 2>&1) is too old; the savestate is zstd zip, needs 3.14+ (e.g. uv run --python 3.14 ...)"
    [ -n "${SOCOM_ISO:-}" ] && [ -f "$SOCOM_ISO" ] || die "SOCOM_ISO='${SOCOM_ISO:-}' is not a file; expected your SOCOM CA disc image (SCUS-97545)"
    # An engine image already cut from a savestate is reused.
    [ -f "$WORK/s3core.bin" ] || { [ -n "${SOCOM_SAVESTATE:-}" ] && [ -f "$SOCOM_SAVESTATE" ]; } ||
        die "SOCOM_SAVESTATE='${SOCOM_SAVESTATE:-}' is not a file; expected a PCSX2 .p2s taken at the first logo"
    command -v bsdtar >/dev/null || die "bsdtar not found; install libarchive (bsdtar) to read the disc image"
}

make_elf() {
    mkdir -p "$WORK"
    bsdtar -xOf "$SOCOM_ISO" SCUS_975.45 > "$WORK/SCUS_975.45"
    [ -s "$WORK/SCUS_975.45" ] || die "SCUS_975.45 not found in '$SOCOM_ISO'; expected the NTSC-U disc SCUS-97545"
    [ -z "${SOCOM_SAVESTATE:-}" ] ||
        python3 "$RECIPE/extract_s3core.py" "$SOCOM_SAVESTATE" "$WORK/s3core.bin"
    python3 "$RECIPE/make_merged_elf.py" "$WORK/SCUS_975.45" "$WORK/s3core.bin" "$WORK/socom_ca_merged.elf"
}

# SOCOM_DEPS_DIR: folder with <name>-src already fetched; skips CMake downloads.
local_deps_args() {
    local dir name
    [ -n "${SOCOM_DEPS_DIR:-}" ] || return 0
    [ -d "$SOCOM_DEPS_DIR" ] || die "SOCOM_DEPS_DIR='$SOCOM_DEPS_DIR' is not a folder; expected one holding <name>-src"
    for dir in "$SOCOM_DEPS_DIR"/*-src; do
        name="$(basename "$dir" -src)"
        echo "-DFETCHCONTENT_SOURCE_DIR_${name^^}=$dir"
    done
}

configure_and_build() { # target
    mapfile -t deps < <(local_deps_args)
    # RelWithDebInfo, not Release: Release turns LTO on, and PGO (optimize_socom.sh)
    # relinks these same objects, which must be plain ones.
    cmake -S "$REPO" -B "$BUILD" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DCMAKE_CXX_FLAGS="-msse4.1" -DCMAKE_C_FLAGS="-msse4.1" \
        "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O2 -g1 -DNDEBUG" \
        "-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O2 -g1 -DNDEBUG" \
        -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF -DPS2X_ENABLE_RUNNER_UNITY_BUILD=ON "${aot_args[@]}" "${deps[@]}" >/dev/null
    cmake --build "$BUILD" --target "$1" -j "$JOBS"
}

recompile() {
    local out="$WORK/generated"
    mkdir -p "$out"
    sed -e "s#@SOCOM_ELF@#$WORK/socom_ca_merged.elf#" -e "s#@SOCOM_OUT@#$out#" \
        -e "s#@SOCOM_CSV@#$CONF/functions-compact.csv#" "$CONF/socom-ca.toml.in" > "$WORK/socom-ca.toml"
    "$BUILD/ps2xRecomp/ps2_recomp" "$WORK/socom-ca.toml"
}

# Vector unit programs, so one compile gives the playable runner.
prepare_aot() {
    local captures="${SOCOM_CAPTURES:-$WORK/captures}"
    # shellcheck source=../tools/pgo/socom_speed_env.sh
    source "$REPO/tools/pgo/socom_speed_env.sh"
    # shellcheck source=../tools/pgo/aot_sources.sh
    source "$REPO/tools/pgo/aot_sources.sh"
    ensure_vu_programs "$WORK/socom_ca_merged.elf" "$captures"
    VU1_PROGS="$captures/vu1_progs" VU0_PROGS="$captures/vu0_progs"
    AOT_INC="$WORK/aot/vu1_program.inc" VU0_INC="$WORK/aot/vu0_programs.inc"
    VU1_GENERATE_FLAGS="$SOCOM_GENERATE_FLAGS" VU0_GENERATE_FLAGS="$SOCOM_VU0_GENERATE_FLAGS"
    generate_aot
    aot_args=("-DPS2X_VU1_AOT_INC=$AOT_INC" "${vu0_flag[@]}")
}

install_generated() {
    local out="$WORK/generated" rt="$REPO/ps2xRuntime"
    # register_functions.cpp is tracked upstream; the generated one is no diff.
    git -C "$REPO" update-index --skip-worktree ps2xRuntime/src/runner/register_functions.cpp 2>/dev/null || true
    cp "$out"/*.cpp "$rt/src/runner/"
    cp "$out"/ps2_recompiled_*.h "$rt/include/"
}

main() {
    case "${1:-}" in -h|--help) usage; return ;; esac
    check_inputs
    make_elf
    configure_and_build ps2_recomp
    recompile
    [ "${1:-}" = "--recomp-only" ] && { echo "recompiled code ready in $WORK/generated"; return; }
    install_generated
    prepare_aot
    configure_and_build ps2EntryRunner
    echo "done. To play: SOCOM_ISO=\"$SOCOM_ISO\" $REPO/scripts/play_socom.sh"
}

main "$@"
