#!/bin/bash
# Builds the fastest runner: instrument, play 90 s, rebuild with the profile.
set -eu
source "$(dirname "$0")/socom_env.sh"
# PGO_BUILD e AOT_INC trocam o destino para comparar dois geradores lado a lado.
BUILD="${PGO_BUILD:-$REPO/build/pgo_best}"
PROFILE="$BUILD/profile"
# RUNNER_OBJECTS: pasta ps2xRuntime de um build sem LTO (RelWithDebInfo) do runner.
RUNNER_OBJECTS="${RUNNER_OBJECTS:-$REPO/build/fast/ps2xRuntime}"
# VU1_PROGS e VU0_PROGS: capturas de PS2X_VU1_DUMP_PROGS / PS2X_VU0_DUMP_PROGS.
VU1_PROGS="${VU1_PROGS:-$REPO/build/vu1_progs}"
AOT_INC="${AOT_INC:-$REPO/build/vu1_aot_mixed/vu1_program.inc}"
TRAIN_SECONDS="${TRAIN_SECONDS:-60}"
# Capturas do VU0 (PS2X_VU0_DUMP_PROGS); sem elas o VU0 fica interpretado.
VU0_PROGS="${VU0_PROGS:-$REPO/build/vu0_progs}"
VU0_INC="${VU0_INC:-$REPO/build/vu0_aot/vu0_programs.inc}"
vu0_flag=()

[ -f "$RUNNER_OBJECTS/CMakeFiles/ps2EntryRunner.dir/link.txt" ] ||
    { echo "compile antes o runner (Unix Makefiles, sem LTO) e aponte RUNNER_OBJECTS" >&2; exit 1; }

# shellcheck source=aot_sources.sh
source "$(dirname "$0")/aot_sources.sh"

# PGO_GAME_CODE=1: perfil também no código recompilado do jogo (build bem mais
# longo). PGO_JOBS limita o ninja, que come memória nas unidades grandes.
# SOCOM_CCACHE=1 reaproveita objetos entre builds (precisa de ccache); o
# cache padrão de 5 GB não cabe o jogo inteiro.
[ -z "${SOCOM_CCACHE:-}" ] || export CCACHE_MAXSIZE="${CCACHE_MAXSIZE:-30G}"
TARGETS=(ps2_runtime ps2_iop)
[ -z "${PGO_GAME_CODE:-}" ] || TARGETS=(ps2EntryRunner)
LINK_FLAGS=""

build_libs() { # $1: compiler flags for this phase
    local deps=() dir name
    for dir in "${SOCOM_DEPS_DIR:-$REPO/build/_deps}"/*-src; do
        # Sem pasta nenhuma o glob volta literal; o CMake baixa as dependencias.
        [ -d "$dir" ] || continue
        name="$(basename "$dir" -src)"
        deps+=("-DFETCHCONTENT_SOURCE_DIR_${name^^}=$dir")
    done
    cmake -S "$REPO" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        "-DCMAKE_CXX_FLAGS=-msse4.1 $1" "-DCMAKE_C_FLAGS=-msse4.1 $1" \
        "-DCMAKE_CXX_FLAGS_RELWITHDEBINFO=-O2 -g1 -DNDEBUG" \
        "-DCMAKE_C_FLAGS_RELWITHDEBINFO=-O2 -g1 -DNDEBUG" \
        -DPS2X_ENABLE_AGRESSIVE_LOGS=OFF "-DPS2X_ENABLE_SCCACHE=${SOCOM_CCACHE:+ON}" \
        "-DPS2X_VU1_AOT_INC=$AOT_INC" "${vu0_flag[@]}" -DPS2X_BUILD_TEST=OFF \
        -DPS2X_BUILD_STUDIO=OFF -DPS2X_BUILD_ANALYZER=OFF \
        -DPS2X_BUILD_RECOMP=OFF "-DCMAKE_EXE_LINKER_FLAGS=$LINK_FLAGS" \
        "${deps[@]}" > "$BUILD.cmake.log"
    ninja -C "$BUILD" ${PGO_JOBS:+-j "$PGO_JOBS"} "${TARGETS[@]}" > "$BUILD.ninja.log"
}

relink() { # $1: output name, $2: extra linker arguments
    local command rebuilt unity object
    # Com o código do jogo no PGO o ninja já ligou o runner inteiro.
    if [ -n "${PGO_GAME_CODE:-}" ]; then
        cp --remove-destination "$BUILD/ps2xRuntime/ps2EntryRunner" "$BUILD/$1"
        return 0
    fi
    # PGO_FRESH_OBJECTS=1: objetos do mesmo checkout, nada fica velho.
    rebuilt=""
    if [ -z "${PGO_FRESH_OBJECTS:-}" ]; then
        rebuilt="$(python3 "$REPO/tools/pgo/rebuild_runner_units.py" "$(dirname "$RUNNER_OBJECTS")" \
            "$REPO" "$BUILD")"
    fi
    command="$(cat "$RUNNER_OBJECTS/CMakeFiles/ps2EntryRunner.dir/link.txt")"
    while read -r unity object; do
        [ -n "$unity" ] || continue
        command="${command/ $unity.o / $object }"
        case "$command" in *" $object "*) ;; *)
            echo "link.txt sem o objeto '$unity.o'" >&2; exit 1 ;;
        esac
    done <<< "$rebuilt"
    command="${command/ -o ps2EntryRunner / -o $BUILD/$1 }"
    command="${command/ libps2_runtime.a / $BUILD/ps2xRuntime/libps2_runtime.a }"
    command="${command/ ..\/ps2xIOP\/libps2_iop.a / $BUILD/ps2xIOP/libps2_iop.a }"
    case "$command" in *"$BUILD/ps2xIOP/libps2_iop.a"*) ;; *)
        echo "link.txt sem as libs esperadas" >&2; exit 1 ;;
    esac
    (cd "$RUNNER_OBJECTS" && eval "$command $2")
}

train() { # $@: extra env; ends the game cleanly so the profile gets written
    local pid
    if [ -n "${TRAIN_HEADLESS:-}" ]; then
        # Sem janela: o SIGTERM encerra o laço do host e passa pelo mesmo _Exit.
        env "${GAME_ENV[@]}" PS2X_HEADLESS=1 "$@" "$BUILD/ps2EntryRunner_generate" "$SOCOM_ELF" \
            > "$BUILD/train.log" 2>&1 &
        pid=$!
        sleep "$TRAIN_SECONDS"
        kill -TERM "$pid"
        wait "$pid" || true
        return 0
    fi
    env "${GAME_ENV[@]}" "$@" "$BUILD/ps2EntryRunner_generate" "$SOCOM_ELF" \
        > "$BUILD/train.log" 2>&1 &
    pid=$!
    sleep "$TRAIN_SECONDS"
    hyprctl dispatch "hl.dsp.window.close({ window = \"pid:$pid\" })"
    wait "$pid"
}

mkdir -p "$BUILD" "$(dirname "$AOT_INC")"
# PGO_SKIP=1: sem treino nem perfil, para iterar em código novo.
if [ -n "${PGO_SKIP:-}" ]; then
    generate_aot
    build_libs ""
    relink ps2EntryRunner_plain ""
    echo "pronto: $BUILD/ps2EntryRunner_plain"
    exit 0
fi
rm -rf "$PROFILE"
generate_aot
gcc -O2 -c "$REPO/tools/pgo/gcov_exit.c" -o "$BUILD/gcov_exit.o"
[ -z "${PGO_GAME_CODE:-}" ] || LINK_FLAGS="-Wl,--wrap=_Exit $BUILD/gcov_exit.o"
build_libs "-fprofile-generate=$PROFILE -fprofile-update=prefer-atomic"
relink ps2EntryRunner_generate "-Wl,--wrap=_Exit $BUILD/gcov_exit.o -lgcov"
# Duas rodadas somam o perfil: VU0 interpretado e VU0 compilado.
# TRAIN_ENV="PS2X_VU1_GPU_CLIP=1" treina com chaves a mais nas duas.
# shellcheck disable=SC2086
train ${TRAIN_ENV:-}
# shellcheck disable=SC2086
train PS2X_VU0_AOT=1 ${TRAIN_ENV:-}
[ -n "$(ls -A "$PROFILE")" ] || { echo "nenhum perfil em $PROFILE" >&2; exit 1; }
# -fprofile-correction: contadores de threads diferentes chegam inconsistentes
# e sem ela o GCC aborta com "profile data is not flow-consistent".
LINK_FLAGS=""
build_libs "-fprofile-use=$PROFILE -fprofile-partial-training -fprofile-correction -Wno-missing-profile"
relink ps2EntryRunner_use ""
echo "pronto: $BUILD/ps2EntryRunner_use"
