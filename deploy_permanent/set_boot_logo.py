#!/usr/bin/env python3
"""Convert ANY local image (PNG/JPG/BMP/WebP/SVG) into an FX3 7.02 OGB1 RGBA4444 RLE boot splash
and upload it to /setting/opengate_boot.rle over the guarded FX3 USB runner (0 writes to /usr).

Requires:
  - ffmpeg in PATH (e.g. `brew install ffmpeg` on macOS)
  - ziglang installed in the repo .venv (or current Python / $FX3_ZIG_PYTHON)
  - ArcaneLantern/fx3-open-gate-test sibling clone (or $FX3_KIT_DIR) with its USB Python venv

Usage:
  python3 set_boot_logo.py /path/to/logo.png [--invert] [--scale 0.58] [--bg black] [--build-only | --go]
  python3 set_boot_logo.py --clear [--build-only | --go]
"""
from __future__ import annotations
import argparse
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
LOGO_SO = HERE / "libJit_fx3_logo.so"
LOGO_HDR = HERE / "logo_payload.h"
MAX_RLE_BYTES = 56000  # leaves generous room under Sony's 65,520-byte libJit upload cap


def find_zig_python() -> str:
    candidates = []
    if os.environ.get("FX3_ZIG_PYTHON"):
        candidates.append(Path(os.environ["FX3_ZIG_PYTHON"]))
    candidates.extend([
        REPO / ".venv" / "bin" / "python",
        REPO / ".venv" / "Scripts" / "python.exe",
        Path(sys.executable),
    ])
    for cand in candidates:
        if cand.is_file():
            r = subprocess.run([str(cand), "-c", "import ziglang"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if r.returncode == 0:
                return str(cand)
    raise SystemExit(
        "Could not find a Python environment with ziglang installed.\n"
        "Run deploy_permanent/setup_and_build.command or `python3 -m venv .venv && .venv/bin/pip install ziglang`."
    )


def find_usb_python() -> str:
    if os.environ.get("FX3_USB_PYTHON"):
        p = Path(os.environ["FX3_USB_PYTHON"])
        if p.is_file():
            return str(p)
    kit_candidates = []
    if os.environ.get("FX3_KIT_DIR"):
        kit_candidates.append(Path(os.environ["FX3_KIT_DIR"]))
    kit_candidates.extend([REPO.parent / "fx3-open-gate-test", REPO / "fx3-open-gate-test"])
    for root in kit_candidates:
        for rel in (
            Path("macos/.venv/bin/python"),
            Path(".venv/bin/python"),
            Path("windows/.venv/Scripts/python.exe"),
            Path(".venv/Scripts/python.exe"),
        ):
            p = root / rel
            if p.is_file():
                return str(p)
    raise SystemExit(
        "Could not find fx3-open-gate-test USB Python venv.\n"
        "Set FX3_KIT_DIR=/path/to/fx3-open-gate-test or FX3_USB_PYTHON=/path/to/python."
    )


def find_ffmpeg() -> str:
    for cand in (
        shutil.which("ffmpeg"),
        "/opt/homebrew/bin/ffmpeg",
        "/usr/local/bin/ffmpeg",
        "/usr/bin/ffmpeg",
    ):
        if cand and Path(cand).is_file():
            return cand
    sys.exit("ffmpeg not found in PATH or /opt/homebrew/bin. Install with `brew install ffmpeg` (macOS) or your package manager.")


def encode_image_to_ogb1(src: Path, bg: str, scale: float, invert: bool, preview: Path | None) -> bytes:
    ffmpeg = find_ffmpeg()

    max_w = max(16, int(round(640 * scale)))
    max_h = max(16, int(round(480 * scale)))

    def render_raw(smooth: str) -> bytes:
        fg_chain = "format=rgba"
        if invert:
            fg_chain += ",negate=negate_alpha=0"
        fg_chain += f",scale={max_w}:{max_h}:force_original_aspect_ratio=decrease:flags=lanczos{smooth}"
        filt = (
            f"color=c={bg}:s=640x480:d=1[bg];"
            f"[0:v]{fg_chain}[fg];"
            f"[bg][fg]overlay=(W-w)/2:(H-h)/2:shortest=1,format=rgb24"
        )
        raw_bytes = subprocess.run([
            ffmpeg, "-v", "error",
            "-i", str(src),
            "-filter_complex", filt,
            "-frames:v", "1",
            "-f", "rawvideo",
            "-pix_fmt", "rgb24",
            "pipe:1",
        ], check=True, stdout=subprocess.PIPE).stdout
        if len(raw_bytes) != 640 * 480 * 3:
            sys.exit(f"Unexpected rendered frame size: {len(raw_bytes)} bytes")
        return raw_bytes

    def rle_encode(raw_bytes: bytes, mask: int) -> tuple[int, bytes]:
        runs = []
        prev = None
        cnt = 0
        for i in range(0, len(raw_bytes), 3):
            r4 = (raw_bytes[i] >> 4) & mask
            g4 = (raw_bytes[i + 1] >> 4) & mask
            b4 = (raw_bytes[i + 2] >> 4) & mask
            px = (r4 << 12) | (g4 << 8) | (b4 << 4) | 0xF
            if px == prev and cnt < 65535:
                cnt += 1
            else:
                if prev is not None:
                    runs.append((cnt, prev))
                prev = px
                cnt = 1
        if prev is not None:
            runs.append((cnt, prev))
        payload = bytearray(b"OGB1")
        payload += struct.pack("<I", len(runs))
        for c_val, p_val in runs:
            payload += struct.pack("<HH", c_val, p_val)
        return len(runs), bytes(payload)

    raw_sharp = render_raw("")
    if preview:
        subprocess.run([
            ffmpeg, "-y", "-v", "error",
            "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", "640x480", "-i", "pipe:0",
            "-frames:v", "1", str(preview),
        ], input=raw_sharp, check=True)

    attempts = [
        (raw_sharp, 0xF, "4-bit"),
        (raw_sharp, 0xE, "3-bit"),
        (None,      0xE, "3-bit+smooth"),
        (raw_sharp, 0xC, "2-bit"),
        (raw_sharp, 0x8, "1-bit"),
    ]
    payload = b""
    for raw_buf, mask, tag in attempts:
        if raw_buf is None:
            raw_buf = render_raw(",hqdn3d=8:8:0:0")
        n_runs, payload = rle_encode(raw_buf, mask)
        if len(payload) <= MAX_RLE_BYTES:
            print(f"Encoded OGB1 RLE: {n_runs} runs, {len(payload):,} bytes ({tag}, mask=0x{mask:x})")
            return payload

    sys.exit(
        f"Image too complex to fit in 56 KB RLE even after quantization ({len(payload):,} B). "
        "Try a simpler graphic or a smaller --scale."
    )


def compile_uploader(zig_py: str, payload: bytes | None, clear: bool) -> Path:
    flags = [
        zig_py, "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu", "-std=gnu11", "-O2",
        "-Wall", "-Wextra", "-Werror",
        "-fPIC", "-shared", "-fvisibility=hidden", "-nostdlib", "-ffreestanding",
        "-fno-stack-protector", "-fno-builtin", "-fno-asynchronous-unwind-tables",
        "-Wl,-s", "-Wl,-z,max-page-size=4096",
    ]
    if clear:
        flags.append("-DCLEAR_LOGO=1")
    else:
        assert payload is not None
        lines = [
            f"#define LOGO_PAYLOAD_LEN {len(payload)}u",
            "static const uint8_t LOGO_PAYLOAD[] = {",
        ]
        for i in range(0, len(payload), 16):
            chunk = ",".join(f"0x{b:02x}" for b in payload[i:i + 16])
            lines.append(f"  {chunk},")
        lines.append("};")
        LOGO_HDR.write_text("\n".join(lines) + "\n", encoding="utf8")

    try:
        flags += [str(HERE / "logo_uploader.c"), "-o", str(LOGO_SO)]
        subprocess.run(flags, check=True)
    finally:
        if LOGO_HDR.exists():
            LOGO_HDR.unlink()

    sz = LOGO_SO.stat().st_size
    if sz > 65520:
        sys.exit(f"Compiled uploader too large: {sz} > 65520 B")
    print(f"Built {LOGO_SO.name}: {sz:,} B (<= 65,520 B)")
    return LOGO_SO


def main():
    ap = argparse.ArgumentParser(description="Upload or clear a custom FX3 7.02 boot splash (/setting/opengate_boot.rle)")
    ap.add_argument("image", nargs="?", help="Local image file (PNG, JPG, BMP, WebP, SVG)")
    ap.add_argument("--clear", action="store_true", help="Remove /setting/opengate_boot.rle from camera")
    ap.add_argument("--invert", action="store_true", help="Invert RGB colors (use for dark logos on transparent PNGs)")
    ap.add_argument("--scale", type=float, default=0.58, help="Max fraction of 640x480 screen (default: 0.58)")
    ap.add_argument("--bg", default="black", help="Background color (default: black)")
    ap.add_argument("--preview", type=Path, default=None, help="Optional PNG preview output path")
    ap.add_argument("--build-only", action="store_true", help="Build + selftest only; do not talk to USB")
    ap.add_argument("--go", action="store_true", help="Upload to connected FX3 over guarded USB service mode")
    a = ap.parse_args()

    if not a.clear and not a.image:
        sys.exit("Provide an image path or --clear.")

    zig_py = find_zig_python()
    usb_py = find_usb_python()

    payload = None
    if not a.clear:
        src = Path(a.image).expanduser().resolve()
        if not src.is_file():
            sys.exit(f"Image not found: {src}")
        payload = encode_image_to_ogb1(src, a.bg, a.scale, a.invert, a.preview)

    so_path = compile_uploader(zig_py, payload, a.clear)

    cmd = [usb_py, "-I", "-B", str(HERE / "run_deploy.py"), "logo", "--logo-lib", str(so_path)]
    if a.go and not a.build_only:
        cmd.append("--go")
    else:
        cmd.append("--selftest")

    subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
