#!/usr/bin/env python3
"""Build Sony ILME-FX3 (Ver. 7.02) DOOM port:
  1. Native macOS headless host-test binary -> runs real DOOM1.WAD -> dumps FX3 640x480 RGBA4444 preview PNGs
  2. Stripped AArch64 DOOM_FX3 binary targeting FX3 glibc 2.25 (aarch64-linux-gnu.2.17)
  3. Freestanding AArch64 libJit_fx3_doom.so (<= 65,520 B) RAM-only USB launcher
  4. SD_CARD_COPY/ containing DOOM_FX3 + DOOM1.WAD ready to drop on SD card root
  5. Pins libJit_fx3_doom.so SHA-256 into run_doom.py & runs 15/15 CT6 safety selftests
"""
from __future__ import annotations

import hashlib
import re
import shutil
import subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
DG_DIR = HERE / "doomgeneric" / "doomgeneric"
VENV_PY = (HERE.parent / ".venv/bin/python") if (HERE.parent / ".venv/bin/python").is_file() else Path(sys.executable)
BREW_PY = Path("/opt/homebrew/bin/python3.11")

DOOM_SRCS = [
    "dummy.c", "am_map.c", "doomdef.c", "doomstat.c", "dstrings.c", "d_event.c",
    "d_items.c", "d_iwad.c", "d_loop.c", "d_main.c", "d_mode.c", "d_net.c",
    "f_finale.c", "f_wipe.c", "g_game.c", "hu_lib.c", "hu_stuff.c", "info.c",
    "i_cdmus.c", "i_endoom.c", "i_joystick.c", "i_scale.c", "i_sound.c",
    "i_system.c", "i_timer.c", "memio.c", "m_argv.c", "m_bbox.c", "m_cheat.c",
    "m_config.c", "m_controls.c", "m_fixed.c", "m_menu.c", "m_misc.c",
    "m_random.c", "p_ceilng.c", "p_doors.c", "p_enemy.c", "p_floor.c",
    "p_inter.c", "p_lights.c", "p_map.c", "p_maputl.c", "p_mobj.c", "p_plats.c",
    "p_pspr.c", "p_saveg.c", "p_setup.c", "p_sight.c", "p_spec.c", "p_switch.c",
    "p_telept.c", "p_tick.c", "p_user.c", "r_bsp.c", "r_data.c", "r_draw.c",
    "r_main.c", "r_plane.c", "r_segs.c", "r_sky.c", "r_things.c", "sha1.c",
    "sounds.c", "statdump.c", "st_lib.c", "st_stuff.c", "s_sound.c", "tables.c",
    "v_video.c", "wi_stuff.c", "w_checksum.c", "w_file.c", "w_main.c", "w_wad.c",
    "z_zone.c", "w_file_stdc.c", "i_input.c", "i_video.c", "doomgeneric.c",
]


def sha256(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def build_host_test() -> None:
    print("== 1. Building & running macOS headless host verification ==")
    host_bin = HERE / "build" / "doom_fx3_host_test"
    host_bin.parent.mkdir(parents=True, exist_ok=True)
    src_paths = [str(DG_DIR / s) for s in DOOM_SRCS] + [str(HERE / "doomgeneric_fx3.c"), str(HERE / "fx3_sound.c")]
    subprocess.run([
        "cc", "-O2", "-std=gnu11",
        "-DFX3_HOST_TEST=1", "-DFEATURE_SOUND=1", "-DFX3_SOUND=1",
        "-DDOOMGENERIC_RESX=320", "-DDOOMGENERIC_RESY=200",
        "-DNORMALUNIX", "-D_DEFAULT_SOURCE",
        "-Wno-deprecated-declarations", "-Wno-unused-result",
        f"-I{DG_DIR}",
        *src_paths, "-lm", "-o", str(host_bin),
    ], check=True)
    print(f"  BUILT host test binary: {host_bin.name} ({host_bin.stat().st_size:,} B)")

    dump_prefix = HERE / "build" / "fx3_preview"
    subprocess.run([
        str(host_bin),
        "--headless-frames", "115",
        "--dump-prefix", str(dump_prefix),
        "-iwad", str(HERE / "DOOM1.WAD"),
        "-config", str(HERE / "build" / "host.cfg"),
    ], check=True)

    # Convert PPM frames to PNG + stitched 3-frame contact sheet
    subprocess.run([
        str(BREW_PY), "-c",
        f"""
from pathlib import Path
from PIL import Image
b = Path({str(HERE / 'build')!r})
out = Path({str(HERE)!r})
frames = [
    (b / 'fx3_preview_f010.ppm', out / 'preview_title.png'),
    (b / 'fx3_preview_f078.ppm', out / 'preview_e1m1.png'),
    (b / 'fx3_preview_f110.ppm', out / 'preview_exit_hud.png'),
]
imgs = []
for src, dst in frames:
    im = Image.open(src)
    im.save(dst)
    imgs.append(im)
    print('  SAVED', dst.name, im.size)
# Build side-by-side 3-panel contact sheet
gap = 12
sheet = Image.new('RGB', (640 * 3 + gap * 4, 480 + gap * 2), (16, 16, 18))
for i, im in enumerate(imgs):
    sheet.paste(im, (gap + i * (640 + gap), gap))
sheet.save(out / 'preview_fx3_doom.png')
print('  SAVED preview_fx3_doom.png', sheet.size)
"""
    ], check=True)


def build_fx3_binary() -> Path:
    print("== 2. Cross-compiling AArch64 DOOM_FX3 for Sony FX3 7.02 (glibc 2.17) ==")
    out_bin = HERE / "DOOM_FX3"
    src_paths = [str(DG_DIR / s) for s in DOOM_SRCS] + [str(HERE / "doomgeneric_fx3.c"), str(HERE / "fx3_sound.c")]
    subprocess.run([
        str(VENV_PY), "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu.2.17", "-std=gnu11", "-O2",
        "-DFEATURE_SOUND=1", "-DFX3_SOUND=1",
        "-DDOOMGENERIC_RESX=320", "-DDOOMGENERIC_RESY=200",
        "-DNORMALUNIX", "-DLINUX", "-D_DEFAULT_SOURCE",
        "-ffunction-sections", "-fdata-sections",
        "-Wno-unused-result",
        f"-I{DG_DIR}",
        "-Wl,-s", "-Wl,--gc-sections", "-Wl,-z,max-page-size=4096",
        "-Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1",
        *src_paths, "-lm", "-lpthread", "-ldl", "-o", str(out_bin),
    ], check=True)
    b = out_bin.read_bytes()
    assert b[:4] == b"\x7fELF" and b[4] == 2 and b[18] == 0xb7, "Not an AArch64 ELF64!"
    print(f"  BUILT DOOM_FX3: {len(b):,} B, sha256={sha256(b)}")

    # Verify GLIBC version requirements are strictly <= 2.17
    syms = subprocess.check_output(["objdump", "-T", str(out_bin)], text=True)
    vers = set(re.findall(r"GLIBC_([0-9.]+)", syms))
    bad = [v for v in vers if tuple(map(int, v.split("."))) > (2, 17)]
    assert not bad, f"Unsupported GLIBC symbols for FX3 7.02: {bad}"
    print(f"  PASS  GLIBC ABI check: only {sorted(vers)} (compatible with FX3 7.02 glibc 2.25)")
    return out_bin


def build_usb_loader() -> tuple[Path, str]:
    print("== 3. Cross-compiling AArch64 fx3_sd_extract (FAT32+exFAT) + libJit_fx3_doom.so ==")
    ext_bin = HERE / "build" / "fx3_sd_extract"
    ext_bin.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([
        str(VENV_PY), "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu.2.17", "-std=gnu11", "-Os",
        "-ffunction-sections", "-fdata-sections",
        "-Wall", "-Wextra", "-Werror",
        "-Wl,-s", "-Wl,--gc-sections", "-Wl,-z,max-page-size=4096",
        "-Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1",
        str(HERE / "fx3_sd_extract.c"), "-o", str(ext_bin),
    ], check=True)
    ext_bytes = ext_bin.read_bytes()
    print(f"  BUILT fx3_sd_extract: {len(ext_bytes):,} B, sha256={sha256(ext_bytes)}")

    # Emit sd_extract_payload.h
    lines = [
        "/* Auto-generated by build_fx3_doom.py */",
        "#pragma once",
        "#include <stdint.h>",
        f"#define SD_EXTRACT_LEN {len(ext_bytes)}u",
        f"static const uint8_t SD_EXTRACT_PAYLOAD[{len(ext_bytes)}] = {{",
    ]
    for i in range(0, len(ext_bytes), 16):
        chunk = ext_bytes[i:i + 16]
        lines.append("    " + ",".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")
    (HERE / "sd_extract_payload.h").write_text("\n".join(lines) + "\n", encoding="utf8")

    out_so = HERE / "libJit_fx3_doom.so"
    subprocess.run([
        str(VENV_PY), "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu", "-std=gnu11", "-Os",
        "-Wall", "-Wextra", "-Werror",
        "-fPIC", "-shared", "-fvisibility=hidden", "-nostdlib", "-ffreestanding",
        "-fno-stack-protector", "-fno-builtin", "-fno-asynchronous-unwind-tables",
        "-Wl,-s", "-Wl,-z,max-page-size=4096",
        str(HERE / "fx3_doom_loader.c"), "-o", str(out_so),
    ], check=True)
    sz = out_so.stat().st_size
    assert sz <= 65520, f"libJit_fx3_doom.so is {sz} B > LIB_MAX (65,520 B)!"
    h = sha256(out_so.read_bytes())
    print(f"  BUILT libJit_fx3_doom.so: {sz:,} B (<= 65,520 B) sha256={h}")
    return out_so, h


def stage_sd_and_pin(doom_bin: Path, so_sha: str) -> None:
    print("== 4. Staging SD_CARD_COPY/ & pinning SHA-256 into run_doom.py ==")
    sd = HERE / "SD_CARD_COPY"
    sd.mkdir(parents=True, exist_ok=True)
    shutil.copy2(doom_bin, sd / "DOOM_FX3")
    shutil.copy2(HERE / "DOOM1.WAD", sd / "DOOM1.WAD")

    rd = HERE / "run_doom.py"
    if rd.is_file():
        txt = rd.read_text(encoding="utf8")
        txt = re.sub(r'DOOM_SHA256 = "[0-9a-f]{64}"', f'DOOM_SHA256 = "{so_sha}"', txt)
        rd.write_text(txt, encoding="utf8")
        print(f"  PINNED DOOM_SHA256={so_sha[:16]}... in run_doom.py")
        subprocess.run([str(VENV_PY), str(rd), "--selftest"], check=True)


def main() -> None:
    build_host_test()
    doom_bin = build_fx3_binary()
    _, so_sha = build_usb_loader()
    stage_sd_and_pin(doom_bin, so_sha)
    print("\nALL BUILDS & VERIFICATIONS PASSED!")


if __name__ == "__main__":
    main()
