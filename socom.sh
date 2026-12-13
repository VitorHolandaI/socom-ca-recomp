#!/usr/bin/env bash
# From your own disc to the running game.
# Usage: ./socom.sh [OPTIONS] [ISO]
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
die() { echo "error: $*" >&2; exit 1; }

for part in config requirements stages extras; do
    # shellcheck source=/dev/null
    source "$REPO/scripts/installer/$part.sh"
done

usage() {
    cat <<'EOF'
Usage: ./socom.sh [OPTIONS] [ISO]

Build (if needed) and launch SOCOM: U.S. Navy SEALs Combined Assault from your own disc.

Options:
  -h, --help          Show this help message and exit
  --best              Enable GPU vertices, voice commands, experimental 60 FPS
                      (in progress; 30 FPS+ stable), PGO (press F1 during a
                      firefight on the first run; the next run builds the PGO
                      runner), and HD texture loading if already generated
  --fps <N>           Set target frame rate (e.g. 30, or experimental 60 in
                      progress; default: 30)
  --gpu / --no-gpu    Enable or disable GPU vertex processing
  --voice-mode / --no-voice-mode
                      Enable or disable microphone voice commands
  --pc-controls / --pad
                      Use PC keyboard & mouse aim (default) or PS2 pad keys
  --sight-mod / --no-sight-mod
                      Enable or disable over-the-shoulder camera mod (H/F6
                      switches right/left/center in-game)
  --dump-textures     Play while saving seen textures to $SOCOM_WORK/tex_dump
                      (does not run AI upscaling automatically on exit)
  --upscale-textures  Run Real-ESRGAN 4x manually on $SOCOM_WORK/tex_dump ->
                      $SOCOM_WORK/tex_hd_4x without launching the game
  --no-hd             Disable loading HD textures for this run
  --build-only        Build (and run PGO if --best and a training state exists)
                      without launching the game

Environment variables:
  SOCOM_FPS           Target frame rate (default: 30; --best sets 60)
  SOCOM_GPU           1 = GPU vertex processing (--best sets 1)
  SOCOM_VOICE         1 = PSVR/mic voice commands (--best sets 1)
  SOCOM_PC            1 = keyboard & mouse controls (default: 1; 0 = PS2 pad keys)
  SOCOM_SIGHT_MOD     1 = start with over-the-shoulder camera mod (--best sets 1)
  SOCOM_SIGHT         Mouse aim sensitivity, 1+ (default: 3; higher = slower)
  SOCOM_PCSX2         Path/command to PCSX2 (e.g. "flatpak run net.pcsx2.PCSX2")
  SOCOM_WORK          Data/cache folder (default: ~/.local/share/socom-ca)
  SOCOM_REALESRGAN    Path to realesrgan-ncnn-vulkan binary

Examples:
  ./socom.sh ~/socom-ca.iso
  ./socom.sh --fps 30 --pc-controls --sight-mod --voice-mode ~/socom-ca.iso
  ./socom.sh --best ~/socom-ca.iso
  ./socom.sh --dump-textures
  ./socom.sh --upscale-textures
EOF
}

require_positive_int() {
    local flag="$1" val="$2"
    [[ "$val" =~ ^[1-9][0-9]*$ ]] || die "$flag expects a positive integer, got '$val'"
}

main() {
    local best=0 dump_textures=0 upscale_textures=0 no_hd=0 build_only=0
    local fps="" gpu="" voice="" pc="" sight_mod=""
    while [ "$#" -gt 0 ]; do
        case "$1" in
            -h | --help) usage; return ;;
            --best) best=1 ;;
            --fps)
                [ "$#" -ge 2 ] || die "--fps requires a value"
                fps="$2"; require_positive_int "--fps" "$fps"; shift ;;
            --fps=*)
                fps="${1#--fps=}"; require_positive_int "--fps" "$fps" ;;
            --gpu) gpu=1 ;;
            --no-gpu) gpu=0 ;;
            --voice-mode) voice=1 ;;
            --no-voice-mode) voice=0 ;;
            --pc-controls) pc=1 ;;
            --pad) pc=0 ;;
            --sight-mod) sight_mod=1 ;;
            --no-sight-mod) sight_mod=0 ;;
            --dump-textures) dump_textures=1 ;;
            --upscale-textures) upscale_textures=1 ;;
            --no-hd) no_hd=1 ;;
            --build-only) build_only=1 ;;
            -*) die "unknown option '$1'; run './socom.sh --help' for usage" ;;
            *) export SOCOM_ISO="$1" ;;
        esac
        shift
    done
    load_config
    if [ "$upscale_textures" = "1" ]; then
        exec "$REPO/scripts/textures_socom.sh"
    fi
    [ "$best" = "0" ] || apply_best
    [ -z "$fps" ] || export SOCOM_FPS="$fps"
    [ -z "$gpu" ] || export SOCOM_GPU="$gpu"
    [ -z "$voice" ] || export SOCOM_VOICE="$voice"
    [ -z "$pc" ] || export SOCOM_PC="$pc"
    [ -z "$sight_mod" ] || export SOCOM_SIGHT_MOD="$sight_mod"
    ask SOCOM_ISO "Path to your SOCOM CA disc image (SCUS-97545)"
    check_requirements
    check_iso
    save_config
    build_stage
    optimize_stage
    save_config
    if [ "$build_only" = "1" ]; then
        return 0
    fi
    [ "$dump_textures" = "0" ] || export SOCOM_HD_DUMP=1
    [ "$no_hd" = "0" ] || export SOCOM_HD=0
    exec "$REPO/scripts/play_socom.sh"
}

main "$@"
