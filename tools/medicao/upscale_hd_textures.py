#!/usr/bin/env python3
"""Offline 4x texture upscaler for PS2X_TEX_DUMP_DIR -> PS2X_TEX_REPLACE_DIR."""

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from PIL import Image, ImageFilter


def find_realesrgan(explicit: str | None) -> str | None:
    if explicit:
        return explicit if Path(explicit).is_file() else None
    if found := shutil.which("realesrgan-ncnn-vulkan"):
        return found
    repo_root = Path(__file__).resolve().parents[2]
    bundled = repo_root / "build" / "tools" / "realesrgan" / "realesrgan-ncnn-vulkan"
    return str(bundled) if bundled.is_file() else None


def upscale_with_pillow(src: Path, dst: Path, scale: int) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    with Image.open(src) as im:
        rgba = im.convert("RGBA")
        r, g, b, a = rgba.split()
        target_size = (rgba.width * scale, rgba.height * scale)
        rgb = Image.merge("RGB", (r, g, b)).resize(target_size, Image.Resampling.LANCZOS)
        rgb = rgb.filter(ImageFilter.UnsharpMask(radius=1.2, percent=140, threshold=2))
        alpha = a.resize(target_size, Image.Resampling.LANCZOS)
        r2, g2, b2 = rgb.split()
        Image.merge("RGBA", (r2, g2, b2, alpha)).save(dst, format="PNG")


def upscale_with_realesrgan(
    bin_path: str, model: str, todo: list[Path], input_dir: Path, output_dir: Path, scale: int
) -> None:
    with tempfile.TemporaryDirectory(prefix="ps2_ai_tex_") as tmp:
        rgb_in = Path(tmp) / "in"
        rgb_out = Path(tmp) / "out"
        rgb_in.mkdir()
        rgb_out.mkdir()
        for src in todo:
            with Image.open(src) as im:
                im.convert("RGB").save(rgb_in / src.name, format="PNG")

        cmd = [bin_path, "-i", str(rgb_in), "-o", str(rgb_out), "-s", str(scale), "-n", model, "-f", "png"]
        models_dir = Path(bin_path).resolve().parent / "models"
        if models_dir.is_dir():
            cmd.extend(["-m", str(models_dir)])
        subprocess.run(cmd, check=True)

        for src in todo:
            dst = output_dir / src.relative_to(input_dir)
            dst.parent.mkdir(parents=True, exist_ok=True)
            ai_rgb_path = rgb_out / src.name
            if not ai_rgb_path.is_file():
                upscale_with_pillow(src, dst, scale)
                continue
            with Image.open(ai_rgb_path) as ai_im, Image.open(src) as orig_im:
                r, g, b = ai_im.convert("RGB").split()
                alpha = orig_im.convert("RGBA").getchannel("A").resize(ai_im.size, Image.Resampling.LANCZOS)
                Image.merge("RGBA", (r, g, b, alpha)).save(dst, format="PNG")


def main() -> int:
    parser = argparse.ArgumentParser(description="Upscale dumped PS2 PNG textures to HD")
    parser.add_argument("input_dir", type=Path)
    parser.add_argument("output_dir", type=Path)
    parser.add_argument("--scale", type=int, default=4, choices=(2, 3, 4))
    parser.add_argument("--model", default="realesrgan-x4plus")
    parser.add_argument("--max-input-dim", type=int, default=512)
    parser.add_argument("--realesrgan", default=None)
    parser.add_argument("--existing-dir", type=Path, default=None)
    args = parser.parse_args()

    if not args.input_dir.is_dir():
        print(f"error: input_dir does not exist: {args.input_dir}", file=sys.stderr)
        return 1

    args.output_dir.mkdir(parents=True, exist_ok=True)
    existing_dir = args.existing_dir if args.existing_dir is not None else args.output_dir
    existing_names = {p.name for p in existing_dir.rglob("*.png")} if existing_dir.is_dir() else set()
    seen_names: set[str] = set()

    pngs = sorted(args.input_dir.rglob("*.png"))
    todo = []
    skipped = 0
    for p in pngs:
        if p.name in existing_names or p.name in seen_names:
            continue
        with Image.open(p) as im:
            hi = max(im.width, im.height)
        if hi > args.max_input_dim or hi < 8:
            skipped += 1
            continue
        seen_names.add(p.name)
        todo.append(p)
    if not todo:
        print(f"all eligible textures already upscaled in {args.output_dir} (skipped {skipped})")
        return 0

    realesrgan = find_realesrgan(args.realesrgan)
    if realesrgan and args.scale == 4:
        upscale_with_realesrgan(realesrgan, args.model, todo, args.input_dir, args.output_dir, args.scale)
        print(f"upscaled {len(todo)} new textures ({len(pngs)} total) with {args.model} -> {args.output_dir}")
        return 0

    for src in todo:
        dst = args.output_dir / src.relative_to(args.input_dir)
        upscale_with_pillow(src, dst, args.scale)
    print(f"upscaled {len(todo)} new textures ({len(pngs)} total) {args.scale}x (pillow) -> {args.output_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
