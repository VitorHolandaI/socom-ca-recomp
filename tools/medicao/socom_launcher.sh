#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"

export SOCOM_STATE="${SOCOM_STATE:-$REPO_ROOT/socom_ca_slot1.ps2state}"
source "$REPO_ROOT/tools/pgo/socom_env.sh"
source "$REPO_ROOT/tools/medicao/runner_jogo.sh"
JOGO_RUNNER="$(runner_do_jogo "$REPO_ROOT")"

while true; do
    echo ""
    echo "=== SOCOM Combined Assault Launcher ==="
    echo "1) 1080p + Aniso 16x + CAS + Texturas IA 4x [padrao]"
    echo "2) 1080p + Aniso 16x + CAS (texturas PS2 originais)"
    echo "3) 4K (6x) + Aniso 16x + CAS + Texturas IA 4x"
    echo "4) PS2 Original (640x448)"
    echo "5) Converter novas texturas dumpadas com Real-ESRGAN 4x"
    echo "0) Sair"
    read -rp "Escolha [1]: " mode
    mode="${mode:-1}"

    case "$mode" in
        0)
            exit 0
            ;;
        5)
            "$REPO_ROOT/tools/medicao/convert_hd_textures.sh"
            continue
            ;;
        1)
            GL_SCALE=3
            GL_ANISO=16
            GL_POST=cas
            USE_AI=1
            MODE_LABEL="1080p + Aniso 16x + CAS + IA 4x"
            break
            ;;
        2)
            GL_SCALE=3
            GL_ANISO=16
            GL_POST=cas
            USE_AI=0
            MODE_LABEL="1080p + Aniso 16x + CAS (PS2 originais)"
            break
            ;;
        3)
            GL_SCALE=6
            GL_ANISO=16
            GL_POST=cas
            USE_AI=1
            MODE_LABEL="4K (6x) + Aniso 16x + CAS + IA 4x"
            break
            ;;
        4)
            GL_SCALE=1
            GL_ANISO=1
            GL_POST=""
            USE_AI=0
            MODE_LABEL="PS2 Original (640x448)"
            break
            ;;
        *)
            echo "Opcao invalida: $mode"
            ;;
    esac
done

echo ""
echo "Inicio:"
echo "1) Boot normal [padrao]"
echo "2) Carregar socom_ca_slot1.ps2state"
read -rp "Escolha [1]: " start_opt
start_opt="${start_opt:-1}"
LOAD_STATE_VAL=""
START_LABEL="Boot normal"
if [[ "$start_opt" == "2" ]]; then
    LOAD_STATE_VAL="$SOCOM_STATE"
    START_LABEL="Carregar $SOCOM_STATE"
fi

echo ""
echo "Dump de texturas:"
echo "1) Pasta padrao (tex_dump/) [padrao]"
echo "2) Pasta por fase"
echo "3) Desligado"
read -rp "Escolha [1]: " dump_opt
dump_opt="${dump_opt:-1}"
DUMP_DIR=""
case "$dump_opt" in
    1)
        DUMP_DIR="$REPO_ROOT/build/medicao/tex_dump"
        ;;
    2)
        read -rp "Nome da fase (ex: fase2): " phase_name
        phase_name="${phase_name//\//_}"
        phase_name="${phase_name// /_}"
        if [[ -n "$phase_name" ]]; then
            DUMP_DIR="$REPO_ROOT/build/medicao/tex_dump/$phase_name"
        else
            DUMP_DIR="$REPO_ROOT/build/medicao/tex_dump"
        fi
        ;;
    *)
        DUMP_DIR=""
        ;;
esac

echo ""
echo "Camera (ombro):"
echo "1) Direita [padrao]"
echo "2) Esquerda"
echo "3) Centro"
read -rp "Escolha [1]: " cam_opt
cam_opt="${cam_opt:-1}"
case "$cam_opt" in
    2) CAM_SHOULDER="left" ;;
    3) CAM_SHOULDER="center" ;;
    *) CAM_SHOULDER="right" ;;
esac

echo ""
echo "Tela:"
echo "1) 4:3 [padrao]"
echo "2) Widescreen 16:9 (modo nativo do jogo)"
read -rp "Escolha [1]: " wide_opt
WIDE=0
[[ "$wide_opt" == "2" ]] && WIDE=1

REPLACE_DIR=""
if [[ "$USE_AI" == "1" ]]; then
    REPLACE_DIR="$REPO_ROOT/build/medicao/tex_ai_4x"
fi

echo ""
echo "[socom_launcher] Modo   : $MODE_LABEL"
echo "[socom_launcher] Inicio : $START_LABEL"
echo "[socom_launcher] Dump   : ${DUMP_DIR:-desligado}"
echo "[socom_launcher] IA Dir : ${REPLACE_DIR:-desligado}"
echo "[socom_launcher] Tela   : $([[ $WIDE == 1 ]] && echo 16:9 || echo 4:3)"
echo "[socom_launcher] Camera : $CAM_SHOULDER (offset ${PS2X_CAMERA_OFFSET:-8}, H troca)"
echo ""

escolher_vertices_nativos
exec env "${GAME_ENV[@]}" \
    PS2X_LOAD_STATE="$LOAD_STATE_VAL" \
    PS2X_VU1_GPU_CLIP=1 \
    PS2X_GL_SCALE="$GL_SCALE" \
    PS2X_GL_ANISO="$GL_ANISO" \
    PS2X_GL_POST="$GL_POST" \
    PS2X_TEX_DUMP_DIR="$DUMP_DIR" \
    PS2X_TEX_REPLACE_DIR="$REPLACE_DIR" \
    PS2X_PC_CONTROLS=1 \
    PS2X_PACE_METER=1 \
    PS2X_WIDESCREEN="$WIDE" \
    PS2X_CAMERA_SHOULDER="$CAM_SHOULDER" \
    PS2X_CAMERA_OFFSET="${PS2X_CAMERA_OFFSET:-8}" \
    PS2X_MOUSE_AIM=3 \
    PS2X_ADS_SENS=0.50 \
    "$JOGO_RUNNER" "$SOCOM_ELF"
