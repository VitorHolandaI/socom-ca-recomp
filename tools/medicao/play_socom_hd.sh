#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"

PHASE="${1:-}"
DUMP_DIR="$REPO_ROOT/build/medicao/tex_dump${PHASE:+/$PHASE}"
REPLACE_DIR="$REPO_ROOT/build/medicao/tex_ai_4x"

export SOCOM_STATE="${SOCOM_STATE:-$REPO_ROOT/socom_ca_slot1.ps2state}"
source "$REPO_ROOT/tools/pgo/socom_env.sh"
source "$REPO_ROOT/tools/medicao/runner_jogo.sh"
JOGO_RUNNER="$(runner_do_jogo "$REPO_ROOT")"

LOAD_STATE_VAL=""
if [[ "${LOAD_STATE:-0}" == "1" ]]; then
    LOAD_STATE_VAL="$SOCOM_STATE"
fi

echo "[play_socom_hd] dump -> $DUMP_DIR"
echo "[play_socom_hd] hd   -> $REPLACE_DIR"

escolher_vertices_nativos
exec env "${GAME_ENV[@]}" \
    PS2X_LOAD_STATE="$LOAD_STATE_VAL" \
    PS2X_VU1_GPU_CLIP=1 \
    PS2X_GL_SCALE=3 \
    PS2X_GL_ANISO=16 \
    PS2X_GL_POST=cas \
    PS2X_TEX_DUMP_DIR="$DUMP_DIR" \
    PS2X_TEX_REPLACE_DIR="$REPLACE_DIR" \
    PS2X_PC_CONTROLS=1 \
    PS2X_PACE_METER=1 \
    PS2X_CAMERA_SHOULDER=right \
    PS2X_CAMERA_OFFSET="${PS2X_CAMERA_OFFSET:-8}" \
    PS2X_MOUSE_AIM=3 \
    PS2X_ADS_SENS=0.50 \
    "$JOGO_RUNNER" "$SOCOM_ELF"
