#!/bin/bash
# uso: diff_fotos.sh <rotuloA> <rotuloB> ; pixels diferentes (tolerância 6%)
# entre as fotos de foto_headless.sh, quadro a quadro.
set -eu
source "$(dirname "$0")/env_medicao.sh"
for i in 0 1 2 3; do
    a=$OUT/foto_$1_$i.png; b=$OUT/foto_$2_$i.png
    [ -f "$a" ] && [ -f "$b" ] || { echo "falta '$a' ou '$b'" >&2; exit 1; }
    # compare sai com 1 quando as imagens diferem; o número é o que interessa.
    printf '%s x %s quadro %s: %s\n' "$1" "$2" "$i" \
        "$(magick compare -metric AE -fuzz 6% "$a" "$b" null: 2>&1 || true)"
done
