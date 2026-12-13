#!/bin/bash
# uso: suites.sh <suite...> ; roda só as suítes pedidas (a binária completa
# morre em ps2_memory_tests.cpp:1090, falha anterior a este trabalho)
set -eu
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$HERE/../.." && pwd)
OUT="${MEDICAO_OUT:-$REPO/build/medicao}"; mkdir -p "$OUT"
BUILD="${BUILD_DIR:-$REPO/build}" # outro diretório para sanitizers
cmake --build "$BUILD" --target ps2x_tests -j14 > "$OUT/testes.log" 2>&1 ||
    { grep -m5 -i error "$OUT/testes.log"; exit 1; }
cd "$BUILD/ps2xTest"
flags=$(grep -E '^CXX_(DEFINES|INCLUDES|FLAGS)' CMakeFiles/ps2x_tests.dir/flags.make |
    sed 's/^CXX_[A-Z]* = //' | tr '\n' ' ')
eval "g++ $flags -c '$HERE/suites_main.cpp' -o '$OUT/suites_main.o'"
cmd=$(cat CMakeFiles/ps2x_tests.dir/link.txt)
cmd=${cmd/ -o ps2x_tests / -o $OUT/suites_tests }
cmd=${cmd/CMakeFiles\/ps2x_tests.dir\/src\/main.cpp.o/$OUT/suites_main.o}
eval "$cmd"
for suite in "$@"; do
    rc=0
    result=$(timeout "${SUITE_TIMEOUT:-300}" "$OUT/suites_tests" "$suite" 2>/dev/null) || rc=$?
    echo "$suite $(grep -aE '^(Passed|Failed)' <<<"$result" | tr '\n' ' ') rc=$rc"
done
