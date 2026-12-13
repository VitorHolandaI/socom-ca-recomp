#!/usr/bin/env bash
# Enlarges the textures dumped by play_socom.sh 4x with Real-ESRGAN, on this machine.
# Usage: SOCOM_HD_DUMP=1 scripts/play_socom.sh   then   scripts/textures_socom.sh
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WORK="${SOCOM_WORK:-${XDG_DATA_HOME:-$HOME/.local/share}/socom-ca}"
DUMP="$WORK/tex_dump"
HD="$WORK/tex_hd_4x"
ESRGAN_URL="https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-ubuntu.zip"

die() { echo "error: $*" >&2; exit 1; }

[ -n "$(find "$DUMP" -name '*.png' -print -quit 2>/dev/null)" ] ||
    die "no textures in '$DUMP'; play first with SOCOM_HD_DUMP=1 scripts/play_socom.sh"
command -v uv >/dev/null || die "uv not found; see https://docs.astral.sh/uv/"

ESRGAN="${SOCOM_REALESRGAN:-$WORK/realesrgan/realesrgan-ncnn-vulkan}"
[ -x "$ESRGAN" ] || ESRGAN="$(command -v realesrgan-ncnn-vulkan || true)"
# Without the AI the upscaler would silently use Lanczos; only when asked.
if [ -z "$ESRGAN" ] && [ "${SOCOM_TEX_NO_AI:-0}" != "1" ]; then
    die "Real-ESRGAN not found. Download and unpack:
  curl -L -o /tmp/realesrgan.zip $ESRGAN_URL
  mkdir -p '$WORK/realesrgan' && bsdtar -xf /tmp/realesrgan.zip -C '$WORK/realesrgan'
  chmod +x '$WORK/realesrgan/realesrgan-ncnn-vulkan'
Or SOCOM_TEX_NO_AI=1 to enlarge without AI."
fi

PYTHONDONTWRITEBYTECODE=1 uv run --with pillow python "$REPO/tools/medicao/upscale_hd_textures.py" \
    ${ESRGAN:+--realesrgan "$ESRGAN"} "$DUMP" "$HD"
echo "done: $HD (play_socom.sh loads it by itself)"
