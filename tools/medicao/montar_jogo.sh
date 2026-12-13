#!/usr/bin/env bash
# uso: montar_jogo.sh ; compila com PGO o runner que testar.sh e o launcher abrem.
# Treina sem janela no tiroteio, a cena que mais pesa. SOCOM_STATE troca a cena.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
export SOCOM_STATE="${SOCOM_STATE:-$REPO_ROOT/../ps2recomp/socom_ca_tiroteio.ps2state}"
# Sem isto o gerador reescreve o .pyc versionado de tools/vu1_aot.
export PYTHONDONTWRITEBYTECODE=1
source "$REPO_ROOT/tools/pgo/socom_speed_env.sh"

TRAIN_HEADLESS=1 TRAIN_ENV="$SOCOM_TRAIN_ENV" \
    PGO_BUILD="$REPO_ROOT/build/pgo_atual" \
    AOT_INC="$REPO_ROOT/build/vu1_aot_pending_p/vu1_program.inc" \
    VU0_GENERATE_FLAGS="$SOCOM_VU0_GENERATE_FLAGS" \
    VU1_GENERATE_FLAGS="$SOCOM_GENERATE_FLAGS" \
    exec "$REPO_ROOT/tools/pgo/build_pgo_runner.sh"
