# Long steps leave a mark, so a second run starts where the first stopped.

build_key() { # changes with the code or the disc
    printf '%s %s' "$(git -C "$REPO" rev-parse HEAD)" "$(stat -c '%s-%Y' "$SOCOM_ISO")"
}

build_is_current() {
    local mark="$SOCOM_WORK/stages/build"
    [ -x "${SOCOM_BUILD:-$REPO/build/socom_cmake}/ps2xRuntime/ps2EntryRunner" ] &&
        [ -f "$mark" ] && [ "$(cat "$mark")" = "$(build_key)" ]
}

pcsx2_data_folder() {
    local native="${XDG_CONFIG_HOME:-$HOME/.config}/PCSX2"
    local flatpak="$HOME/.var/app/net.pcsx2.PCSX2/config/PCSX2"
    if [ -n "${SOCOM_PCSX2_DIR:-}" ]; then echo "$SOCOM_PCSX2_DIR"
    elif [ -d "$native" ] || [ ! -d "$flatpak" ]; then echo "$native"
    else echo "$flatpak"; fi
}

# Only the first build needs the engine image, read from a PCSX2 savestate.
engine_state_stage() {
    [ -f "$SOCOM_WORK/s3core.bin" ] && return 0
    [ -n "${SOCOM_SAVESTATE:-}" ] && [ -f "$SOCOM_SAVESTATE" ] && return 0
    ask SOCOM_PCSX2 "Path to your PCSX2 program, with its BIOS already set up (2.8.2 tested)"
    echo "[socom] booting the disc in PCSX2 to read the game engine; it closes by itself"
    PYTHONDONTWRITEBYTECODE=1 python3 "$REPO/tools/socom_recipe/pcsx2_capture.py" \
        "$SOCOM_PCSX2" "$(pcsx2_data_folder)" "$SOCOM_ISO" "$SOCOM_WORK/boot.p2s"
    export SOCOM_SAVESTATE="$SOCOM_WORK/boot.p2s"
}

build_stage() {
    if build_is_current; then
        echo "[socom] game already built"
        return 0
    fi
    engine_state_stage
    echo "[socom] recompiling and building the game; this takes a while"
    "$REPO/scripts/build_socom.sh"
    # A savestate this script made is not an answer to keep for next time.
    [ "${SOCOM_SAVESTATE:-}" != "$SOCOM_WORK/boot.p2s" ] || unset SOCOM_SAVESTATE
    mkdir -p "$SOCOM_WORK/stages"
    build_key > "$SOCOM_WORK/stages/build"
    # An optimized runner from older code must not hide the new build.
    local fast="$SOCOM_WORK/fast/ps2EntryRunner_use"
    [ ! -x "$fast" ] || mv "$fast" "$fast.stale"
}
