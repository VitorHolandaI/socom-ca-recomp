# What --best turns on, and the optimization it asks for.

apply_best() { # only fills what the player has not chosen
    export SOCOM_GPU="${SOCOM_GPU:-1}" SOCOM_VOICE="${SOCOM_VOICE:-1}"
    export SOCOM_FPS="${SOCOM_FPS:-60}" SOCOM_HD="${SOCOM_HD:-1}"
    export SOCOM_OPTIMIZE="${SOCOM_OPTIMIZE:-1}" SOCOM_SIGHT_MOD="${SOCOM_SIGHT_MOD:-1}"
}

optimized_is_current() {
    [ -x "$SOCOM_WORK/fast/ps2EntryRunner_use" ] &&
        [ "$(cat "$SOCOM_WORK/stages/optimize" 2>/dev/null)" = "$(build_key)" ]
}

run_optimizer() {
    echo "[socom] optimizing with your training scene; about 45 minutes, no input needed"
    PGO_GAME_CODE="${PGO_GAME_CODE:-1}" PGO_JOBS="${PGO_JOBS:-8}" \
        "$REPO/scripts/optimize_socom.sh"
    build_key > "$SOCOM_WORK/stages/optimize"
}

# PGO needs one firefight saved by the player; until then the game is played
# unoptimized and F1 writes the training scene.
optimize_stage() {
    local training="$SOCOM_WORK/captures/training.ps2state"
    [ "${SOCOM_OPTIMIZE:-0}" = "1" ] || return 0
    if optimized_is_current; then return 0; fi
    if [ -f "$training" ]; then
        run_optimizer
        return 0
    fi
    mkdir -p "$SOCOM_WORK/captures"
    export PS2X_STATE_FILE="$training"
    echo "[socom] to optimize later: in a mission, during a firefight, press F1 once." \
        "The next run uses that scene."
}
