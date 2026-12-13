#!/bin/bash
# uso: mira_headless.sh <rotulo> <segundos> <trecho>... [-- VAR=valor...]
# Roda sem janela a partir do savestate com um mouse virtual (mouse_virtual.py)
# como único dispositivo evdev e PS2X_TRACE_MOUSE ligado; os trechos são
# <ms>:<dx>,<dy>. Log em $OUT/mira_<rotulo>.log; QUADROS=n1,n2 tira fotos.
set -eu
source "$(dirname "$0")/env_medicao.sh"
label=$1; seconds=$2; shift 2
segments=()
while [ $# -gt 0 ] && [ "$1" != "--" ]; do segments+=("$1"); shift; done
[ $# -gt 0 ] && shift
prefix=$OUT/mira_$label
photo=()
if [ -n "${QUADROS:-}" ]; then
    # Vírgula no fim: com um quadro só o runtime gravaria sem o sufixo .<n>.ppm.
    photo=(PS2X_GL_DUMP_PPM="$prefix" PS2X_GL_DUMP_PPM_FRAME="$QUADROS,999999999")
fi
: > "$prefix.no"
python3 -I "$(dirname "$0")/mouse_virtual.py" --no-arquivo "$prefix.no" "${segments[@]}" &
mouse_pid=$!
trap 'kill $mouse_pid 2>/dev/null || true' EXIT
for _ in $(seq 50); do [ -s "$prefix.no" ] && break; sleep 0.1; done
node=$(cat "$prefix.no")
[ -r "$node" ] || { echo "mouse virtual sem nó legível: '$node', esperado /dev/input/eventN" >&2; exit 1; }
cd "$REPO"
env "${GAME_ENV[@]}" PS2X_HEADLESS=1 PS2X_PC_CONTROLS=1 PS2X_MOUSE_AIM=20 PS2X_TRACE_MOUSE=1 \
    PS2X_EVDEV_DEVICE="$node" PS2X_PAD_IGNORE_FOCUS=1 "${photo[@]}" "$@" \
    timeout -s TERM "$seconds" "${RUNNER_BIN:-$RUNNER}" "$SOCOM_ELF" > "$prefix.log" 2>&1 || true
for ppm in "$prefix".*.ppm; do
    [ -e "$ppm" ] && magick "$ppm" "${ppm%.ppm}.png"
done
echo "linhas [mouse]: $(grep -ac '^\[mouse\]' "$prefix.log")  [mouse:pad]: $(grep -ac '^\[mouse:pad\]' "$prefix.log")"
