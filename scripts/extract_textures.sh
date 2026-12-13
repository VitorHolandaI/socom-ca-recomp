#!/usr/bin/env bash
# Play to collect textures; on closing the game they are enlarged 4x with AI.
# Usage: SOCOM_ISO=disc.iso scripts/extract_textures.sh
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${SOCOM_WORK:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca}"
count() { find "$1" -name '*.png' 2>/dev/null | wc -l; }

before="$(count "$WORK/tex_dump")"
echo "walk through the places you want in HD, then close the game window"
SOCOM_HD_DUMP=1 "$REPO/scripts/play_socom.sh"
echo "textures collected: $(count "$WORK/tex_dump") ($(($(count "$WORK/tex_dump") - before)) new)"
"$REPO/scripts/textures_socom.sh"
echo "textures in HD: $(count "$WORK/tex_hd_4x")"
