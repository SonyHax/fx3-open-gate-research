#!/usr/bin/env python3
"""Build standalone /setting/opengated daemon + exact 503-byte IN-PLACE /usr/bin/startBTCore.sh,
generate og_payload.h, compile guarded libJit_fx3_install.so, libJit_fx3_uninstall.so, and
libJit_fx3_status.so, verify freestanding C SHA-256 bit-exactness, and pin SHA-256s in run_deploy.py.

Prerequisites:
  - Python 3.10+ with `ziglang` installed (`pip install ziglang`)
  - FX3_UNPACKED_DIR pointing to your locally unpacked FX3 7.02 `0700_part_image/dev` directory
  - FX3_KIT_DIR pointing to a local clone of ArcaneLantern/fx3-open-gate-test
"""
import hashlib
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
SITES_H = REPO / "emu" / "build" / "fx3_sites.h"
N4224_H = REPO / "ram_experiments" / "native4224_sites.h"


def lzss_compress(data: bytes) -> bytes:
    """Compact byte-aligned LZSS (4096B window, match 3..18B) so libJit_fx3_install.so stays well under 65,520 B."""
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        flag_pos = len(out)
        out.append(0)
        flags = 0
        for bit in range(8):
            if i >= n:
                break
            best_len, best_dist = 0, 0
            ws = max(0, i - 4095)
            max_l = min(18, n - i)
            if max_l >= 3:
                pat = data[i:i + 3]
                p = data.rfind(pat, ws, i)
                tries = 0
                while p >= 0 and tries < 64:
                    l = 3
                    while l < max_l and data[p + l] == data[i + l]:
                        l += 1
                    if l > best_len:
                        best_len, best_dist = l, i - p
                        if l == max_l:
                            break
                    p = data.rfind(pat, ws, p)
                    tries += 1
            if best_len >= 3:
                flags |= (1 << bit)
                tok = ((best_dist - 1) << 4) | (best_len - 3)
                out.append(tok & 0xFF)
                out.append((tok >> 8) & 0xFF)
                i += best_len
            else:
                out.append(data[i])
                i += 1
        out[flag_pos] = flags
    return bytes(out)


def build_inplace_bt_script(stock_bt: bytes) -> bytes:
    """Dynamically patch the user's own unpacked 503-byte startBTCore.sh in-place.
    Zero vendor script lines are stored in this builder: it keeps the user's shebang
    and active statements, strips blank/comment lines, injects the opengated launch
    hook on line 2, and pads a trailing shell comment back to the exact original length.
    """
    assert len(stock_bt) == 503, f"unexpected startBTCore.sh size {len(stock_bt)} != 503"
    assert sha256(stock_bt) == "e3fabc3c31bafb472b5f3e83d36c2e0c0fa5d1c717e7de64ca75b9ab0f9117b1", (
        "startBTCore.sh SHA-256 does not match Sony ILME-FX3 Ver. 7.02!"
    )
    src_lines = stock_bt.decode("ascii").splitlines()
    assert src_lines and src_lines[0] == "#!/bin/sh", "unexpected shebang in startBTCore.sh"
    out_lines = [
        src_lines[0],
        "[ -x /setting/opengated ] && /setting/opengated --from-fserr </dev/null >/dev/null 2>&1 &",
    ]
    for ln in src_lines[1:]:
        stripped = ln.strip()
        if not stripped or stripped.startswith("#"):
            continue
        out_lines.append(ln)
    patched = ("\n".join(out_lines) + "\n").encode("ascii")
    pad = len(stock_bt) - len(patched)
    assert pad >= 2, f"patched script exceeds 503 bytes ({len(patched)} B)"
    patched = patched + b"#" + b" " * (pad - 2) + b"\n"
    assert len(patched) == len(stock_bt) == 503
    return patched


def find_unpacked_dev() -> Path:
    env = os.environ.get("FX3_UNPACKED_DIR")
    candidates = []
    if env:
        candidates.append(Path(env))
    candidates.extend([
        REPO / "unpacked/firmware.tar_unpacked/0700_part_image/dev",
        REPO.parent / "fx3-firmware-research/unpacked/firmware.tar_unpacked/0700_part_image/dev",
    ])
    for c in candidates:
        if (c / "nflasha15_unpacked/bin/startBTCore.sh").is_file():
            return c
    raise SystemExit(
        "Could not locate unpacked FX3 7.02 firmware (nflasha15_unpacked/bin/startBTCore.sh).\n"
        "Set FX3_UNPACKED_DIR=/path/to/unpacked/firmware.tar_unpacked/0700_part_image/dev"
    )


def sha256(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def emit_byte_array(lines: list[str], name: str, data: bytes):
    digest = hashlib.sha256(data).digest()
    lines.append(f"#define {name}_LEN {len(data)}u")
    lines.append(f"static const uint8_t {name}_SHA256[32] = {{")
    lines.append("    " + ",".join(f"0x{b:02x}" for b in digest[:16]) + ",")
    lines.append("    " + ",".join(f"0x{b:02x}" for b in digest[16:]))
    lines.append("};")
    lines.append(f"static const uint8_t {name}[{len(data)}] = {{")
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        lines.append("    " + ",".join(f"0x{b:02x}" for b in chunk) + ",")
    lines.append("};")


def main():
    dev = find_unpacked_dev()
    n15 = dev / "nflasha15_unpacked"
    stock_bt_path   = n15 / "bin/startBTCore.sh"
    stock_fs_path   = n15 / "bin/fserr.sh"
    stock_gfp_path  = n15 / "bin/get_finger_print.sh"
    stock_imdb_path = n15 / "lib/libIMDB.so"

    # 0. Generate fx3_sites.h and native4224_sites.h if not already present
    env = os.environ.copy()
    env.setdefault("FX3_UNPACKED_DIR", str(dev))
    env.setdefault("FX3_RESEARCH_DIR", str(REPO))
    if not SITES_H.is_file():
        print("Generating emu/build/fx3_sites.h via emu/gen_sites.py ...")
        subprocess.run([sys.executable, str(REPO / "emu/gen_sites.py")], check=True, env=env)
    if not N4224_H.is_file():
        print("Generating ram_experiments/native4224_sites.h via ram_experiments/build_native4224.py ...")
        subprocess.run([sys.executable, str(REPO / "ram_experiments/build_native4224.py")], check=True, env=env)

    # 1. Build standalone AArch64 /setting/opengated targeting Sony FX3 glibc 2.25 (GLIBC_2.17)
    daemon_bin = HERE / "opengated"
    subprocess.run([
        sys.executable, "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu.2.17", "-std=gnu11", "-Os",
        "-ffunction-sections", "-fdata-sections",
        "-Wall", "-Wextra", "-Werror",
        "-Wl,-s", "-Wl,--gc-sections", "-Wl,-z,max-page-size=4096",
        "-Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1",
        str(HERE / "opengated.c"), str(HERE / "og_scopes.c"), "-ldl", "-o", str(daemon_bin),
    ], check=True)
    daemon_bytes = daemon_bin.read_bytes()
    print(f"BUILT opengated: {len(daemon_bytes):,} B, sha256={sha256(daemon_bytes)}")

    # 2. Dynamically construct EXACT 503-byte IN-PLACE /usr/bin/startBTCore.sh from user's unpacked stock file
    stock_bt = stock_bt_path.read_bytes()
    patched_bt = build_inplace_bt_script(stock_bt)
    patched_bt_path = HERE / "bt_inplace.sh"
    patched_bt_path.write_bytes(patched_bt)
    if os.name != "nt":
        subprocess.run(["/bin/sh", "-n", str(patched_bt_path)], check=True)
    print(f"BUILT bt_inplace.sh: EXACT {len(patched_bt)} B (sh -n OK), sha256={sha256(patched_bt)}")

    # 3. Emit og_payload.h (LZSS-compressed daemon keeps libJit_fx3_install.so ~53KB << 65,520B USB JIT limit)
    daemon_lzss = lzss_compress(daemon_bytes)
    print(f"COMPRESSED opengated LZSS: {len(daemon_bytes):,} B -> {len(daemon_lzss):,} B")
    lines = [
        "/* Auto-generated by build_deploy.py — LZSS-compressed /setting/opengated + exact 503B in-place startBTCore.sh */",
        "#pragma once",
        "#include <stdint.h>",
    ]
    emit_byte_array(lines, "OG_DAEMON_LZSS", daemon_lzss)
    daemon_sha = hashlib.sha256(daemon_bytes).digest()
    lines.append(f"#define OG_DAEMON_LEN {len(daemon_bytes)}u")
    lines.append("static const uint8_t OG_DAEMON_SHA256[32] = {")
    lines.append("    " + ",".join(f"0x{b:02x}" for b in daemon_sha[:16]) + ",")
    lines.append("    " + ",".join(f"0x{b:02x}" for b in daemon_sha[16:]))
    lines.append("};")
    emit_byte_array(lines, "OG_BT_INPLACE", patched_bt)
    (HERE / "og_payload.h").write_text("\n".join(lines) + "\n", encoding="utf8")

    # 4. Verify freestanding C SHA-256 bit-for-bit on host against hashlib.sha256
    host_bin = HERE / ("sha_host_test.exe" if os.name == "nt" else "sha_host_test")
    subprocess.run([
        sys.executable, "-m", "ziglang", "cc",
        "-O2", "-Wall", "-Wextra", "-DMODE_UNINSTALL=0", "-DHOST_SHA_TEST=1",
        str(HERE / "installer.c"), "-o", str(host_bin),
    ], check=True)
    for target_p in (daemon_bin, stock_bt_path, patched_bt_path, stock_fs_path, stock_gfp_path, stock_imdb_path):
        want = sha256(target_p.read_bytes())
        got = subprocess.check_output([str(host_bin), str(target_p)], text=True).strip()
        assert got == want, f"SHA-256 mismatch on {target_p.name}: got={got} want={want}"
        print(f"  PASS  C sha256 matches hashlib on {target_p.name}: {got[:16]}...")
    host_bin.unlink()

    # 5. Cross-compile AArch64 libJit_fx3_install.so, libJit_fx3_uninstall.so, and libJit_fx3_status.so
    shas = {}
    for name, mode in (("libJit_fx3_install.so", 0), ("libJit_fx3_uninstall.so", 1)):
        out_p = HERE / name
        subprocess.run([
            sys.executable, "-m", "ziglang", "cc",
            "-target", "aarch64-linux-gnu", "-std=gnu11", "-Os",
            "-Wall", "-Wextra", "-Werror",
            "-fPIC", "-shared", "-fvisibility=hidden", "-nostdlib", "-ffreestanding",
            "-fno-stack-protector", "-fno-builtin", "-fno-asynchronous-unwind-tables",
            "-Wl,-s", "-Wl,-z,max-page-size=4096",
            f"-DMODE_UNINSTALL={mode}",
            str(HERE / "installer.c"), "-o", str(out_p),
        ], check=True)
        sz = out_p.stat().st_size
        assert sz <= 65520, f"{name} is {sz} B > LIB_MAX (65520 B)!"
        h = sha256(out_p.read_bytes())
        shas[name] = h
        print(f"  BUILT {name}: {sz:,} B (<= 65,520 B) sha256={h}")

    status_p = HERE / "libJit_fx3_status.so"
    subprocess.run([
        sys.executable, "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu", "-std=gnu11", "-O2",
        "-Wall", "-Wextra", "-Werror",
        "-fPIC", "-shared", "-fvisibility=hidden", "-nostdlib", "-ffreestanding",
        "-fno-stack-protector", "-fno-builtin", "-fno-asynchronous-unwind-tables",
        "-Wl,-s", "-Wl,-z,max-page-size=4096",
        str(HERE / "status_check.c"), "-o", str(status_p),
    ], check=True)
    shas["libJit_fx3_status.so"] = sha256(status_p.read_bytes())
    print(f"  BUILT libJit_fx3_status.so: {status_p.stat().st_size:,} B sha256={shas['libJit_fx3_status.so']}")

    # 6. Pin exact SHA-256s in run_deploy.py
    rd = HERE / "run_deploy.py"
    txt = rd.read_text(encoding="utf8")
    txt = re.sub(r'INSTALL_SHA256 = "[0-9a-f]{64}"', f'INSTALL_SHA256 = "{shas["libJit_fx3_install.so"]}"', txt)
    txt = re.sub(r'UNINSTALL_SHA256 = "[0-9a-f]{64}"', f'UNINSTALL_SHA256 = "{shas["libJit_fx3_uninstall.so"]}"', txt)
    txt = re.sub(r'STATUS_SHA256 = "[0-9a-f]{64}"', f'STATUS_SHA256 = "{shas["libJit_fx3_status.so"]}"', txt)
    rd.write_text(txt, encoding="utf8")
    print("Pinned all 3 SHA-256s into run_deploy.py.")


if __name__ == "__main__":
    main()
