#!/bin/bash
# uso: som_headless.sh <rotulo> <segundos> [VAR=valor...]
# Boot sem janela e sem savestate, gravando o som em $OUT/som_<rotulo>.wav e o
# log em .log; no fim imprime o nível do WAV. PS2X_PAD_SCRIPT ou
# PS2X_PAD_AUTOCROSS nas variáveis conduzem os menus; QUADROS=600,1200 tira
# fotos desses quadros em $OUT/som_<rotulo>.<n>.png. RUNNER_BIN troca o binário.
set -eu
source "$(dirname "$0")/env_medicao.sh"
label=$1; seconds=$2; shift 2
prefix=$OUT/som_$label
photo=()
if [ -n "${QUADROS:-}" ]; then
    # Vírgula no fim: com um quadro só o runtime gravaria sem o sufixo .<n>.ppm.
    photo=(PS2X_GL_DUMP_PPM="$prefix" PS2X_GL_DUMP_PPM_FRAME="$QUADROS,999999999")
fi
cd "$REPO"
env "${GAME_ENV[@]}" PS2X_HEADLESS=1 PS2X_LOAD_STATE= PS2X_SPU2_TRACE=1 \
    PS2X_DUMP_AUDIO_WAV="$prefix.wav" PS2X_DUMP_AUDIO_WAV_SECONDS="$seconds" "${photo[@]}" "$@" \
    timeout -s TERM "$seconds" "${RUNNER_BIN:-$RUNNER}" "$SOCOM_ELF" > "$prefix.log" 2>&1 || true
for ppm in "$prefix".*.ppm; do
    [ -e "$ppm" ] && magick "$ppm" "${ppm%.ppm}.png"
done
grep -a '\[spu2\]' "$prefix.log" | tail -1
python3 -I "$(dirname "$0")/wav_nivel.py" "$prefix.wav"
