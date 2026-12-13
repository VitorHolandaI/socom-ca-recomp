#!/bin/bash
# uso: bateria.sh [rodadas] ; roda sozinho, sem janela, e só escreve logs.
# Uso autônomo: precisa de uv, do runner e dos SOCOM_* do socom_env.sh.
# Saída em $BATERIA_OUT (padrão build/bateria_<data>): leia resumo.txt.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
rounds=${1:-5}
source "$here/env_medicao.sh" || exit 1
dest="${BATERIA_OUT:-$REPO/build/bateria_$(date +%Y%m%d_%H%M)}"
mkdir -p "$dest"
export MEDICAO_OUT="$dest"
ncpu=$(nproc)
base="ALVO_FPS=60 PS2X_VU1_NATIVE=1 PS2X_VU1_GPU_CLIP=1"
# rótulo|cpus|variáveis; cpus vazio = todas. Edite aqui para novas variações.
CONFIGS=(
    "base|0-3|$base"
    "todas_cpus||$base"
    "metade|0-$((ncpu / 2 - 1))|$base"
    "pin_pcores||$base PS2X_PIN_PCORES=1"
    "thread_vu1_gs|0-3|$base PS2X_VU_GS_THREAD=1"
    "thread_gs|0-3|$base PS2X_VU_GS_THREAD=1 PS2X_GS_THREAD=1"
    "sem_gpu_clip|0-3|ALVO_FPS=60 PS2X_VU1_NATIVE=1"
    "sem_vu1_nativo|0-3|ALVO_FPS=60"
    "res_2x|0-3|$base PS2X_GL_SCALE=2"
)

# PS2X_PIN_PCORES só existe em CPU híbrida (Intel com núcleos P e E).
[ -d /sys/devices/cpu_core ] || {
    for i in "${!CONFIGS[@]}"; do
        [[ ${CONFIGS[i]} == pin_pcores* ]] && unset "CONFIGS[$i]"
    done
}

info() {
    {
        echo "data: $(date -Is)"; echo "kernel: $(uname -sr)"
        lscpu | grep -E "Model name|^CPU\(s\)|Thread|Core|MHz"
        grep -E "MemTotal" /proc/meminfo
        cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor 2>/dev/null
        echo "runner: ${RUNNER_BIN:-$RUNNER}"; ls -l "${RUNNER_BIN:-$RUNNER}"
        echo "commit: $(git -C "$REPO" rev-parse HEAD 2>/dev/null)"
        echo "rodadas: $rounds"; printf 'config: %s\n' "${CONFIGS[@]}"
    } > "$dest/info.txt" 2>&1
}

roda_uma() {
    local label=$1 cpus=$2 vars=$3 round=$4 line
    local pin=()
    [ -n "$cpus" ] && pin=(taskset -c "$cpus")
    # shellcheck disable=SC2086
    line=$("${pin[@]}" "$here/velocidade.sh" "${label}_$round" ${SOCOM_HEADLESS:+PS2X_HEADLESS=1} $vars \
        2> "$dest/${label}_$round.err" | tail -1)
    [ -n "$line" ] || line="${label}_$round: FALHOU (veja ${label}_$round.err)"
    echo "$line" | tee -a "$dest/linhas.txt"
}

info
: > "$dest/linhas.txt"
# Alterna as configurações a cada rodada: o PC muda de humor ao longo do tempo.
for round in $(seq "$rounds"); do
    for config in "${CONFIGS[@]}"; do
        IFS='|' read -r label cpus vars <<< "$config"
        roda_uma "$label" "$cpus" "$vars" "$round"
    done
done
# Rodadas que falharam ficam fora da mediana, mas seguem em linhas.txt.
grep "fps do jogo" "$dest/linhas.txt" | python3 -I "$here/resumo_pares.py" > "$dest/resumo.txt" 2>&1
grep -c FALHOU "$dest/linhas.txt" >> "$dest/resumo.txt"
if command -v perf > /dev/null; then
    "$here/perf_threads.sh" base PS2X_HEADLESS=1 $base > "$dest/perf_base.txt" 2>&1
fi
echo "pronto: $dest/resumo.txt"
