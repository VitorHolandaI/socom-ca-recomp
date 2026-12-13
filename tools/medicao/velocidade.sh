#!/bin/bash
# uso: velocidade.sh <rotulo> [VAR=valor...] ; relógio do jogo por segundo real
set -eu
source "$(dirname "$0")/env_medicao.sh"
export "${GAME_ENV[@]}" RUNNER_BIN="${RUNNER_BIN:-$RUNNER}" SOCOM_ELF REPO_DIR="$REPO" MEDICAO_OUT="$OUT"
label=$1; shift
uv run -q --with numpy python -I "$(dirname "$0")/velocidade.py" "$label" "$@"
