#!/bin/bash
# uso: foto_headless.sh <rotulo> [VAR=valor...] ; 4 quadros após o savestate,
# sem janela, em $OUT/foto_<rotulo>_{0..3}.png. RUNNER_BIN troca o binário.
set -eu
source "$(dirname "$0")/env_medicao.sh"
label=$1; shift
prefix=$OUT/foto_$label
# Marca de início: foto de uma rodada anterior com o mesmo rótulo não conta.
: > "$prefix.inicio"
cd "$REPO"
env "${GAME_ENV[@]}" PS2X_HEADLESS=1 PS2X_GL_DUMP_PREFIX="$prefix" "$@" \
    "${RUNNER_BIN:-$RUNNER}" "$SOCOM_ELF" > "$prefix.log" 2>&1 &
pid=$!
for _ in $(seq 120); do
    [ "${prefix}_3.ppm" -nt "$prefix.inicio" ] && break
    kill -0 $pid 2>/dev/null || break
    sleep 1
done
sleep 1
kill -TERM $pid 2>/dev/null || true
wait $pid || true
[ "${prefix}_3.ppm" -nt "$prefix.inicio" ] ||
    { echo "sem os 4 quadros em '${prefix}_N.ppm'; veja $prefix.log" >&2; exit 1; }
for i in 0 1 2 3; do magick "${prefix}_$i.ppm" "${prefix}_$i.png"; done
echo "$prefix"_{0..3}.png
