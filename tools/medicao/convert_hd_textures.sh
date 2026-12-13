#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$REPO_ROOT"

PHASE="${1:-}"
IN_DIR="$REPO_ROOT/build/medicao/tex_dump${PHASE:+/$PHASE}"
OUT_DIR="$REPO_ROOT/build/medicao/tex_ai_4x${PHASE:+/$PHASE}"
EXISTING_DIR="$REPO_ROOT/build/medicao/tex_ai_4x"

exec python3 "$REPO_ROOT/tools/medicao/upscale_hd_textures.py" \
    --realesrgan "$REPO_ROOT/build/tools/realesrgan/realesrgan-ncnn-vulkan" \
    --model realesrgan-x4plus \
    --scale 4 \
    --max-input-dim 512 \
    --existing-dir "$EXISTING_DIR" \
    "$IN_DIR" "$OUT_DIR"
