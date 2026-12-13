#!/usr/bin/env bash
# uso: testar.sh [tiroteio|missao] ; abre a janela direto na missão, sem menus.
# F1 salva e F2 recarrega a cópia de teste; os estados originais não mudam.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
case "${1:-tiroteio}" in
    tiroteio) origem="$REPO_ROOT/../ps2recomp/socom_ca_tiroteio.ps2state" ;;
    missao) origem="$REPO_ROOT/socom_ca_slot1.ps2state" ;;
    *) echo "estado inválido: '$1', esperado tiroteio ou missao" >&2; exit 2 ;;
esac

copia="$REPO_ROOT/build/medicao/teste.ps2state"
mkdir -p "${copia%/*}"
cp "$origem" "$copia"

export SOCOM_STATE="$copia" PS2X_STATE_FILE="$copia" LOAD_STATE=1
export PS2X_WIDESCREEN="${PS2X_WIDESCREEN:-1}"
exec "$REPO_ROOT/tools/medicao/play_socom_hd.sh" teste
