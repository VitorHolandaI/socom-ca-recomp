#!/bin/bash
# Plays the mission savestate with every speed option on. Log: build/pgo_best.
set -eu
source "$(dirname "$0")/socom_env.sh"
[ -x "$RUNNER" ] || { echo "rode antes tools/pgo/build_pgo_runner.sh" >&2; exit 1; }
cd "$REPO"
env "${GAME_ENV[@]}" "$RUNNER" "$SOCOM_ELF" > "$REPO/build/pgo_best/play.log" 2>&1
