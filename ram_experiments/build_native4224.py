#!/usr/bin/env python3
"""Generate + Unicorn-verify FX3 7.02 4224x2816 v3.1 overlay header (native4224_sites.h) for opengated v3.1:
  - Uses HARDWARE-PROVEN L5 (ogsq_fx3_v2) sensor/picture records (proven on live FX3 in C9992.MP4!)
  - R19 (ogfile4224r300_fx3_v1): 4224x2816 at 23.98p, 25p, 29.97p, dual encoder cores,
    CD=0x477 LD=0x486 multi=0x474 ES=0x47a, 300/340 Mbps + Level 6.1, clean 4224x2816 MP4 headers!
  - XAVC S-I 4K (112..117 + comb 9): 4224x2816 All-Intra at 23.98p, 25p, 29.97p!
"""
import json
import os
import struct
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
from unicorn import arm64_const as R

RESEARCH = Path(os.environ.get("FX3_RESEARCH_DIR", Path(__file__).resolve().parent.parent))
DESIGNS  = Path(os.environ.get("FX3_KIT_DIR", RESEARCH.parent / "fx3-open-gate-test")) / "windows/tools/modding/designs"
UP       = Path(os.environ.get("FX3_UPSTREAM_DIR", DESIGNS if (DESIGNS / "ogfile4224r300_fx3_v1.json").is_file() else RESEARCH / "upstream_designs"))
DEV      = Path(os.environ.get("FX3_UNPACKED_DIR", RESEARCH / "unpacked/firmware.tar_unpacked/0700_part_image/dev"))
OUT_DIR  = RESEARCH / "ram_experiments"
OUT_DIR.mkdir(parents=True, exist_ok=True)

W1, H1 = 4224, 2816

DOM_CP     = 0
DOM_AVCAM  = 1
DOM_LIBMPR = 2


def diff_triples(dom, base_addr, b_stk, b_og, b_new):
    assert len(b_stk) == len(b_og) == len(b_new)
    raw = []
    n = len(b_stk)
    i = 0
    while i < n:
        if b_og[i] == b_new[i]:
            i += 1
            continue
        start = i
        while i < n and b_og[i] != b_new[i]:
            i += 1
        raw.append([start, i])

    merged = []
    for s, e in raw:
        if merged and s - merged[-1][1] <= 4 and (e - merged[-1][0]) <= 32:
            merged[-1][1] = e
        else:
            merged.append([s, e])

    out = []
    for s, e in merged:
        pos = s
        while pos < e:
            end = min(pos + 32, e)
            out.append((dom, base_addr + pos, b_stk[pos:end], b_og[pos:end], b_new[pos:end]))
            pos = end
    return out


def main():
    av_stk = (DEV / "nflasha3_unpacked/av-cam.bin").read_bytes()
    lm_stk = (DEV / "nflasha15_unpacked/lib/libmpr.so").read_bytes()

    f38 = json.loads((UP / "ogfile2560_hs_s_fx3_v3.json").read_text())
    fsi = json.loads((UP / "ogfilesi2560_fx3_v2.json").read_text())
    r19 = json.loads((UP / "ogfile4224r300_fx3_v1.json").read_text())

    av_og = bytearray(av_stk); lm_og = bytearray(lm_stk)
    for des in (f38, fsi):
        for p in des["patches"]:
            off = int(p["file_off"], 16)
            nb = bytes.fromhex(p["new"])
            if p["binary"] == "av-cam.bin": av_og[off:off+len(nb)] = nb
            elif p["binary"] == "libmpr.so": lm_og[off:off+len(nb)] = nb

    av_new = bytearray(av_stk); lm_new = bytearray(lm_stk)
    for p in r19["patches"]:
        off = int(p["file_off"], 16)
        nb = bytes.fromhex(p["new"])
        if p["binary"] == "av-cam.bin": av_new[off:off+len(nb)] = nb
        elif p["binary"] == "libmpr.so": lm_new[off:off+len(nb)] = nb

    DESC = 0x395108
    PROFILES = ((0x3AD498, 373), (0x3C4A98, 316))
    prof_map = {}
    for base, cnt in PROFILES:
        for k in range(cnt):
            prof_map[struct.unpack_from("<I", av_stk, base + k * 0x100 + 0x20)[0]] = base + k * 0x100
    for k in (112, 113, 114, 115, 116, 117):
        o = DESC + k * 0x90
        po = prof_map[struct.unpack_from("<I", av_stk, o + 0x28)[0]]
        struct.pack_into("<HH", av_new, o + 0x7E, W1, H1)
        struct.pack_into("<HH", av_new, po + 0x04, W1, H1)
        struct.pack_into("<II", av_new, po + 0x34, W1, H1)
        struct.pack_into("<H", av_new, po + 0x4C, (W1 * 3) // 2)
        struct.pack_into("<H", av_new, po + 0x56, H1 // 2)
        struct.pack_into("<HH", av_new, po + 0x8E, W1, H1)
        av_new[po + 0xA7] = 60
    struct.pack_into("<HH", lm_new, 0x2CB1E4, W1, H1)

    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.mem_map(0, 0x2E2000); uc.mem_write(0, bytes(lm_new[:0x2E2000]))
    uc.mem_map(0x10000000, 0x10000); uc.mem_map(0x100F0000, 0x20000); uc.mem_map(0x10200000, 0x1000)
    uc.reg_write(R.UC_ARM64_REG_CPACR_EL1, 3 << 20)
    def lcall(fn, *args):
        for i, v in enumerate(args): uc.reg_write(getattr(R, f"UC_ARM64_REG_X{i}"), v)
        uc.reg_write(R.UC_ARM64_REG_SP, 0x10100000); uc.reg_write(R.UC_ARM64_REG_LR, 0x10200000)
        uc.emu_start(fn, 0x10200000, count=20000)
        return uc.reg_read(R.UC_ARM64_REG_X0) & 0xFFFFFFFF
    mp4_ok = 0
    for comb in (0, 2, 5, 7, 9):
        for rc in (0, 2):
            for ri in range(2, 0x36):
                uc.mem_write(0x10000000, bytes(0x200))
                req = bytearray(0x40); struct.pack_into("<6I", req, 0xC, comb, 1, ri, rc, 1, 2)
                uc.mem_write(0x10001000, bytes(req))
                lcall(0x21FEC4, 0x10000000, 0x10001000)
                cfg = bytes(uc.mem_read(0x10000018, 0x70))
                uc.mem_write(0x10000400, cfg); uc.mem_write(0x10002000, bytes(0x40))
                rs = lcall(0x221464, 0, 0, 0x10000400, 0, 0, 0x10002000)
                stsd = struct.unpack_from("<HH", bytes(uc.mem_read(0x10002000, 0x14)), 8)
                uc.mem_write(0x10002000, bytes(0x40))
                rp = lcall(0x223110, 0, 0x10000400, 0x10002000)
                po = bytes(uc.mem_read(0x10002000, 0x28))
                if rs == 0 and rp == 0:
                    assert stsd == (W1, H1) and struct.unpack_from("<HH", po, 0x20) == (W1, H1)
                    assert list(struct.unpack_from("<HH", po, 0x24)) == [1, 1]
                    mp4_ok += 1
    assert mp4_ok == 432, mp4_ok
    print(f"PASS  Unicorn libmpr.so (opengated v3.1 4.2K L5+300M): {mp4_ok}/432 configs")

    sites = diff_triples(DOM_AVCAM, 0, av_stk, bytes(av_og), bytes(av_new)) + \
            diff_triples(DOM_LIBMPR, 0, lm_stk, bytes(lm_og), bytes(lm_new))

    blob = bytearray()
    def put(b: bytes) -> int:
        idx = blob.find(b)
        if idx >= 0: return idx
        off = len(blob); blob.extend(b); return off

    entries = [(dom, len(nb), put(sb), put(ob), put(nb), addr) for dom, addr, sb, ob, nb in sites]
    hdr = [
        "/* Auto-generated by build_native4224.py — FX3 7.02 4.2K v3.1 (hardware-proven L5 + R19 300Mbps + S-I 4K) */",
        "#pragma once",
        "#include <stdint.h>",
        f"#define N4224_W {W1}u",
        f"#define N4224_H {H1}u",
        "#define N4224_DOM_CP     0u",
        "#define N4224_DOM_AVCAM  1u",
        "#define N4224_DOM_LIBMPR 2u",
        "struct n4224_site { uint8_t dom; uint8_t len; uint16_t stk_off; uint16_t og_off; uint16_t new_off; uint32_t addr; };",
        f"#define N4224_SITE_COUNT {len(entries)}u",
        f"static const uint8_t N4224_BLOB[{len(blob)}] = {{",
    ]
    for i in range(0, len(blob), 16):
        hdr.append("    " + ",".join(f"0x{b:02x}" for b in blob[i:i+16]) + ",")
    hdr.append("};")
    hdr.append(f"static const struct n4224_site N4224_SITES[{len(entries)}] = {{")
    for dom, ln, os_, oo_, on_, addr in entries:
        hdr.append(f"    {{ {dom}u, {ln}u, {os_}u, {oo_}u, {on_}u, 0x{addr:08x}u }},")
    hdr.append("};")

    hdr_path = OUT_DIR / "native4224_sites.h"
    hdr_path.write_text("\n".join(hdr) + "\n")
    print(f"Wrote {hdr_path.name}: {len(entries)} sites, dedup blob={len(blob):,} B")


if __name__ == "__main__":
    main()
