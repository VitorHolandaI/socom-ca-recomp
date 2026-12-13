#!/bin/bash
# uso: andar.sh <rotulo> [VAR=valor...] ; anda com W e fotografa só a janela do jogo
set -eu
source "$(dirname "$0")/env_medicao.sh"
label=$1; shift
cd "$REPO"
env "${GAME_ENV[@]}" "$@" "$RUNNER" "$SOCOM_ELF" > "$OUT/walk_$label.log" 2>&1 &
pid=$!
close() { kill -0 $pid 2>/dev/null && hyprctl dispatch "hl.dsp.window.close({ window = \"pid:$pid\" })" >/dev/null; wait $pid || true; }
trap close EXIT
timeout 30 tail --pid=$pid -f /dev/null || true
focused() { [ "$(hyprctl activewindow -j | jq .pid)" = "$pid" ]; }
hyprctl dispatch "hl.dsp.focus({ window = \"pid:$pid\" })" >/dev/null
timeout 2 tail --pid=$pid -f /dev/null || true
shot() {
    focused || { echo "janela do jogo sem foco, abortando ($1)"; exit 1; }
    local geometry
    geometry=$(hyprctl activewindow -j | jq -r '"\(.at[0]),\(.at[1]) \(.size[0])x\(.size[1])"')
    grim -g "$geometry" "$OUT/walk_${label}_$1.png"
}
shot start
for step in 1 2 3; do
    focused || { echo "perdeu o foco antes da tecla"; exit 1; }
    wtype -P w -s 3000 -p w
    shot walk$step
done
echo ok
