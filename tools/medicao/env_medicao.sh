# Caminhos comuns dos scripts de medição.
source "$(dirname "${BASH_SOURCE[0]}")/../pgo/socom_env.sh"
OUT="${MEDICAO_OUT:-$REPO/build/medicao}"
mkdir -p "$OUT"
