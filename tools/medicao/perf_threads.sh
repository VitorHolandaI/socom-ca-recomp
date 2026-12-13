#!/bin/bash
# uso: perf_threads.sh <rotulo> [VAR=valor...] ; perfil de CPU por thread, sem
# janela: 35 s (PERF_ESPERA) para o savestate assentar, 20 s de amostra. RUNNER_BIN troca o
# binário. Grava $OUT/perf_<rotulo>.data e imprime threads e símbolos do topo.
set -eu
source "$(dirname "$0")/env_medicao.sh"
label=$1; shift
data=$OUT/perf_$label.data
cd "$REPO"
env "${GAME_ENV[@]}" PS2X_HEADLESS=1 "$@" "${RUNNER_BIN:-$RUNNER}" "$SOCOM_ELF" > "$OUT/perf_$label.log" 2>&1 &
pid=$!
timeout "${PERF_ESPERA:-35}" tail --pid=$pid -f /dev/null || true
kill -0 $pid 2>/dev/null || { echo "o jogo saiu antes da amostra; veja $OUT/perf_$label.log" >&2; exit 1; }
# cycles:u: perf_event_paranoid=2 não deixa amostrar o kernel sem root.
timeout -s INT 20 perf record -q -F 499 -e cycles:u -p $pid -o "$data" > /dev/null 2>&1 || true
kill -TERM $pid 2>/dev/null || true
wait $pid || true
echo "== $label: por thread"
perf report -i "$data" --sort comm --stdio 2>/dev/null | grep -v '^#' | grep -v '^$' | head -8
echo "== $label: símbolos"
perf report -i "$data" --sort comm,symbol --stdio 2>/dev/null | grep -v '^#' | grep -v '^$' | head -14
