# VU microprograms to C++, sourced by build_pgo_runner.sh and build_socom.sh.
# Reads REPO, VU1_PROGS, VU0_PROGS, AOT_INC, VU0_INC and the *_GENERATE_FLAGS.
# Sets vu0_flag, the CMake argument for the VU0 file (empty without captures).

generate_aot() {
    local blobs=("$VU1_PROGS"/*.bin)
    [ -f "${blobs[0]}" ] || { echo "no microprogram blob in $VU1_PROGS" >&2; exit 1; }
    mkdir -p "$(dirname "$AOT_INC")" "$(dirname "$VU0_INC")"
    vu0_flag=()
    # VU1_GENERATE_FLAGS=--fmac-lanes turns on four-lane FMAC (optional).
    # shellcheck disable=SC2086
    python3 "$REPO/tools/vu1_aot/generate.py" "${blobs[0]}" \
        "$VU1_PROGS/inventory.json" "$AOT_INC" --interpret-unliftable ${VU1_GENERATE_FLAGS:-}
    [ -f "$VU0_PROGS/inventory.json" ] || return 0
    # This entry reads flags and diverged in PS2X_VU0_AOT_CHECK: stays exact.
    # shellcheck disable=SC2086
    python3 "$REPO/tools/vu1_aot/generate_vu0.py" "$VU0_PROGS" "$VU0_INC" \
        --exact-entry 647f2224c859b92a:0x0 ${VU0_GENERATE_FLAGS:-}
    vu0_flag=("-DPS2X_VU0_AOT_INC=$VU0_INC")
}

# Recorded programs win; without them they are read out of the merged ELF.
ensure_vu_programs() { # $1: merged ELF, $2: captures folder
    [ -f "$2/vu1_progs/inventory.json" ] && return 0
    PYTHONDONTWRITEBYTECODE=1 python3 "$REPO/tools/socom_recipe/extract_vu_programs.py" "$1" "$2"
}
