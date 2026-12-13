# Shared settings for the PGO build and play scripts; override by env var.
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
SOCOM_ELF="${SOCOM_ELF:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca/socom_ca_merged.elf}"
SOCOM_ISO="${SOCOM_ISO:-$HOME/Downloads/socom-ca.iso}"
SOCOM_CD_ROOT="${SOCOM_CD_ROOT:-$HOME/.cache/socom-ca-disc}"
SOCOM_STATE="${SOCOM_STATE:-$REPO/socom_ca_mission_start.ps2state}"

for needed in "$SOCOM_ELF" "$SOCOM_ISO" "$SOCOM_CD_ROOT" "$SOCOM_STATE"; do
    # return: este arquivo é carregado com source, e exit fecharia o terminal.
    [ -e "$needed" ] || { echo "caminho inexistente: '$needed' (ajuste SOCOM_*)" >&2; return 1; }
done

source "$(dirname "${BASH_SOURCE[0]}")/socom_speed_env.sh"
GAME_ENV=(
    DISPLAY="${DISPLAY:-:0}" "${SOCOM_SPEED_ENV[@]}"
    PS2X_TRACE_FPS=1 PS2X_DISABLE_DEBUG_UI=1
    # PROBE_S0 instala os stubs do overlay; sem ela o boot trava.
    PS2X_PROBE_S0=1 PS2X_BIND_ANY=1 PS2X_LOAD_STATE="$SOCOM_STATE"
    PS2X_CD_ROOT="$SOCOM_CD_ROOT" PS2X_CD_IMAGE="$SOCOM_ISO"
)
RUNNER="$REPO/build/pgo_best/ps2EntryRunner_use"
