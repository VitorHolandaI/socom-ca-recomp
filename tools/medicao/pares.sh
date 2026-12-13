#!/bin/bash
# uso: pares.sh <rodadas> <rotulo>:"VAR=v VAR=v" <rotulo>:"..." [...]
# Alterna as configurações rodada a rodada e resume em medianas. Com janela:
# sem ela o FPS oscila demais. SOCOM_HEADLESS=1 volta ao modo sem janela.
# RUNNER_BIN=/caminho dentro das variáveis troca o binário daquele lado.
set -eu
here="$(dirname "$0")"
rounds=$1; shift
# Guardadas para o resumo: um tee no stderr sobrescreveria uma saída em arquivo.
lines=""
window=${SOCOM_HEADLESS:+PS2X_HEADLESS=1}
for round in $(seq "$rounds"); do
    for config in "$@"; do
        label=${config%%:*}
        # shellcheck disable=SC2086
        line=$(taskset -c 0-3 "$here/velocidade.sh" "${label}_$round" $window ${config#*:} 2>&1 | tail -1)
        echo "$line"
        lines+="$line"$'\n'
    done
done
printf '%s' "$lines" | python3 -I "$here/resumo_pares.py"
