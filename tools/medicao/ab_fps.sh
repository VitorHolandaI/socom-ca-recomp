#!/bin/bash
# uso: ab_fps.sh <rotulo> <segundos> [VAR=valor...] ; FPS parado no savestate
set -eu
source "$(dirname "$0")/env_medicao.sh"
label=$1; seconds=$2; shift 2
out=$OUT/ab_$label.log
cd "$REPO"
env "${GAME_ENV[@]}" "$@" "${BIN:-$RUNNER}" "$SOCOM_ELF" > "$out" 2>&1 &
pid=$!
timeout "$seconds" tail --pid=$pid -f /dev/null || true
if kill -0 $pid 2>/dev/null; then
    hyprctl dispatch "hl.dsp.window.close({ window = \"pid:$pid\" })" >/dev/null
fi
rc=0; wait $pid || rc=$?
# descarta os primeiros 20 relatórios (carregamento)
grep -a '\[perf\] FPS' "$out" | tail -n +21 | awk -v l="$label" -v rc="$rc" '
  {split($0,a,"FPS: "); split(a[2],b," "); v=b[1]+0; s+=v; n++; if(v<30)low++; if(min==""||v<min)min=v}
  END{if(n) printf "%s: rc=%s n=%d media=%.2f min=%.1f abaixo30=%.0f%%\n", l, rc, n, s/n, min, 100*low/n; else print l": sem dados rc="rc}'
grep -a -m5 -iE 'mismatch|terminate|what\(\)|Segmentation|exception' "$out" || true
