#!/bin/bash
# religa o runner PGO com as libs atuais, sem retreinar; $1 = nome do binário
set -eu
source "$(dirname "$0")/env_medicao.sh"
B=$REPO/build/pgo_best
ninja -C "$B" ps2_runtime ps2_iop > "$B.ninja.log"
cmd=$(cat "$REPO/build/fast/ps2xRuntime/CMakeFiles/ps2EntryRunner.dir/link.txt")
cmd=${cmd/ -o ps2EntryRunner / -o $B/$1 }
cmd=${cmd/ libps2_runtime.a / $B/ps2xRuntime/libps2_runtime.a }
cmd=${cmd/ ..\/ps2xIOP\/libps2_iop.a / $B/ps2xIOP/libps2_iop.a }
(cd "$REPO/build/fast/ps2xRuntime" && eval "$cmd")
