#!/usr/bin/env bash
# Video with a diagonal line sweeping between two captures of the same frame.
# Usage: make_wipe.sh BEFORE AFTER OUT.mp4 [seconds]   (images or videos)
set -euo pipefail

die() { echo "error: $*" >&2; exit 1; }
[ $# -ge 3 ] || die "expected BEFORE AFTER OUT.mp4 [seconds], got $# arguments"
seconds="${4:-8}"
[[ "$seconds" =~ ^[1-9][0-9]*$ ]] || die "seconds='$seconds' is invalid; expected a whole number"

input_flags() { # a still image has to be repeated to last
    case "${1,,}" in *.png | *.jpg | *.jpeg) echo "-loop 1 -framerate 30" ;; esac
}
for file in "$1" "$2"; do [ -f "$file" ] || die "'$file' is not a file"; done

fit="scale=1920:1080:force_original_aspect_ratio=decrease,pad=1920:1080:-1:-1,setsar=1,format=gbrp"
# The line leans by 0.35 and crosses the whole picture and back once.
edge="X+(Y-H/2)*0.35-(W*1.3*(0.5-0.5*cos(2*PI*T/$seconds))-W*0.15)"
# shellcheck disable=SC2046
ffmpeg -v error -y $(input_flags "$1") -i "$1" $(input_flags "$2") -i "$2" -filter_complex \
    "[0:v]$fit[a];[1:v]$fit[b];[a][b]blend=all_expr='if(lt(abs($edge),3),255,if(lt($edge,0),A,B))',format=yuv420p" \
    -t "$seconds" -r 30 -movflags +faststart "$3"
echo "written $3"
