#!/usr/bin/env python3
"""Convert any PNG/JPG/SVG/BMP image into a 640x480 24-bit Windows BMP (OPENGATE_BOOT.BMP)
ready for the Sony ILME-FX3 (Ver. 7.02) custom boot splash screen.

Uses ffmpeg (or macOS sips fallback) — zero third-party Python packages required.
"""
import argparse
import shutil
import subprocess
import sys
from pathlib import Path


def main():
    ap = argparse.ArgumentParser(description="Convert any image to FX3 640x480 OPENGATE_BOOT.BMP")
    ap.add_argument("input", help="Source image (PNG, JPG, BMP, WebP, etc.)")
    ap.add_argument("-o", "--output", default="OPENGATE_BOOT.BMP", help="Output BMP path (default: OPENGATE_BOOT.BMP)")
    ap.add_argument("--bg", default="black", help="Background color behind transparent/letterboxed images (default: black)")
    ap.add_argument("--scale", type=float, default=0.58, help="Max fraction of 640x480 frame occupied by logo (default: 0.58; use 1.0 for full-bleed)")
    ap.add_argument("--invert", action="store_true", help="Invert RGB colors of foreground (great for black-on-transparent logos on a black boot screen)")
    ap.add_argument("--preview", help="Optional PNG preview path")
    a = ap.parse_args()

    src = Path(a.input).expanduser().resolve()
    dst = Path(a.output).expanduser().resolve()
    if not src.is_file():
        sys.exit(f"Input file not found: {src}")

    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        sys.exit("ffmpeg not found in PATH. Install with `brew install ffmpeg` (macOS) or your package manager.")

    max_w = max(16, int(round(640 * a.scale)))
    max_h = max(16, int(round(480 * a.scale)))

    # Build filtergraph: optional RGB-only invert (preserves alpha!), crisp Lanczos fit, composite over solid bg
    fg_chain = "format=rgba"
    if a.invert:
        fg_chain += ",negate=negate_alpha=0"
    fg_chain += f",scale={max_w}:{max_h}:force_original_aspect_ratio=decrease:flags=lanczos"

    filt = (
        f"color=c={a.bg}:s=640x480:d=1[bg];"
        f"[0:v]{fg_chain}[fg];"
        f"[bg][fg]overlay=(W-w)/2:(H-h)/2:shortest=1,format=bgr24"
    )

    subprocess.run([
        ffmpeg, "-y", "-v", "error",
        "-i", str(src),
        "-filter_complex", filt,
        "-frames:v", "1",
        "-c:v", "bmp",
        str(dst),
    ], check=True)

    sz = dst.stat().st_size
    print(f"Wrote {dst} ({sz:,} bytes, 640x480 24-bit BMP)")

    if a.preview:
        prev = Path(a.preview).expanduser().resolve()
        subprocess.run([ffmpeg, "-y", "-v", "error", "-i", str(dst), "-frames:v", "1", str(prev)], check=True)
        print(f"Preview: {prev}")


if __name__ == "__main__":
    main()
