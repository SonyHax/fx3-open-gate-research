#!/usr/bin/env python3
"""Build standalone AArch64 /tmp_wbshd/fx3_raw_recd + LZSS-embedded libJit_fx3_raw_launch.so (<= 65,520 B)
and pin SHA-256 into run_raw_rec.py.
"""
import hashlib, re, subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
VENV_PY = (HERE.parent / ".venv/bin/python") if (HERE.parent / ".venv/bin/python").is_file() else Path(sys.executable)


def lzss_compress(data: bytes) -> bytes:
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        fp = len(out); out.append(0); flags = 0
        for bit in range(8):
            if i >= n: break
            bl, bd = 0, 0
            ws = max(0, i - 4095); ml = min(18, n - i)
            if ml >= 3:
                pat = data[i:i+3]; p = data.rfind(pat, ws, i); tries = 0
                while p >= 0 and tries < 64:
                    l = 3
                    while l < ml and data[p+l] == data[i+l]: l += 1
                    if l > bl:
                        bl, bd = l, i - p
                        if l == ml: break
                    p = data.rfind(pat, ws, p); tries += 1
            if bl >= 3:
                flags |= (1 << bit)
                tok = ((bd - 1) << 4) | (bl - 3)
                out.append(tok & 0xff); out.append((tok >> 8) & 0xff)
                i += bl
            else:
                out.append(data[i]); i += 1
        out[fp] = flags
    return bytes(out)


def main():
    recd_bin = HERE / "fx3_raw_recd"
    subprocess.run([
        str(VENV_PY), "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu.2.17", "-std=gnu11", "-O3",
        "-ffunction-sections", "-fdata-sections",
        "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
        "-Wall", "-Wextra", "-Werror",
        "-Wl,-s", "-Wl,--gc-sections", "-Wl,--build-id=none", "-Wl,-z,max-page-size=4096",
        "-Wl,--dynamic-linker=/lib/ld-linux-aarch64.so.1",
        str(HERE / "fx3_raw_recd.c"), "-ldl", "-lpthread", "-o", str(recd_bin),
    ], check=True)
    rb = recd_bin.read_bytes()
    lz = lzss_compress(rb)
    print(f"BUILT fx3_raw_recd: {len(rb):,} B -> LZSS {len(lz):,} B")

    lines = [
        "#pragma once", "#include <stdint.h>",
        f"#define RAW_RECD_LEN {len(rb)}u",
        f"#define RAW_RECD_LZSS_LEN {len(lz)}u",
        f"static const uint8_t RAW_RECD_LZSS[{len(lz)}] = {{",
    ]
    for i in range(0, len(lz), 16):
        lines.append("  " + ",".join(f"0x{b:02x}" for b in lz[i:i+16]) + ",")
    lines.append("};")
    (HERE / "raw_recd_payload.h").write_text("\n".join(lines) + "\n", encoding="utf8")

    out_p = HERE / "libJit_fx3_raw_launch.so"
    subprocess.run([
        str(VENV_PY), "-m", "ziglang", "cc",
        "-target", "aarch64-linux-gnu", "-std=gnu11", "-Os",
        "-Wall", "-Wextra", "-Werror",
        "-fPIC", "-shared", "-fvisibility=hidden", "-nostdlib", "-ffreestanding",
        "-fno-stack-protector", "-fno-builtin", "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
        "-Wl,-s", "-Wl,-z,norelro", "-Wl,--build-id=none", "-Wl,-z,max-page-size=4096",
        str(HERE / "raw_launcher.c"), "-o", str(out_p),
    ], check=True)
    data = out_p.read_bytes()
    assert len(data) <= 65520, f"launcher too big: {len(data)} B"
    sha = hashlib.sha256(data).hexdigest()
    print(f"BUILT {out_p.name}: {len(data):,} B (<= 65,520 B) sha256={sha}")

    rp = HERE / "run_raw_rec.py"
    txt = re.sub(r'LAUNCH_SHA256 = "[0-9a-f]{64}"', f'LAUNCH_SHA256 = "{sha}"', rp.read_text(encoding="utf8"))
    rp.write_text(txt, encoding="utf8")
    print("Pinned LAUNCH_SHA256 in run_raw_rec.py.")

if __name__ == "__main__":
    main()
