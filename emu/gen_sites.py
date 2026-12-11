#!/usr/bin/env python3
"""Generate FX3 7.02 C site/guard tables for opengated v3.3 with 3 cleanly isolated feature groups:
  - GRP_REC  (1): 3.8K Open Gate 24/25/30p (ogsq_fx3_v2 + ogfile2560_hs_s_fx3_v3 + ogfilesi2560_fx3_v2 + outsz2560 + S16)
  - GRP_PB   (2): Hardware-verified avdec32_fx3_v1 in-camera 3:2 playback fix
  - GRP_SQ60 (4): Hardware-verified S&Q 60fps->24p Full-Frame 3:2 Open Gate (C9991.MP4: 0xae0 -> col 2 -> 1920x1280)
                  Completely isolated from GRP_REC (4K) so S&Q transitions match C9991.MP4 byte-for-byte!
"""
import hashlib
import json
import os
import struct
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB
from unicorn import arm_const as A

RESEARCH = Path(os.environ.get("FX3_RESEARCH_DIR", Path(__file__).resolve().parent.parent))
DESIGNS  = Path(os.environ.get("FX3_KIT_DIR", RESEARCH.parent / "fx3-open-gate-test")) / "windows/tools/modding/designs"
UP       = Path(os.environ.get("FX3_UPSTREAM_DIR", DESIGNS if (DESIGNS / "ogsq_fx3_v2.json").is_file() else RESEARCH / "upstream_designs"))
DEV      = Path(os.environ.get("FX3_UNPACKED_DIR", RESEARCH / "unpacked/firmware.tar_unpacked/0700_part_image/dev"))
OUT      = RESEARCH / "emu/build"
OUT.mkdir(parents=True, exist_ok=True)

CP_BASE = 0x108000
STORED_REC_ADDR_8C0 = 0x01FDE5C4  # mode 12 (0x8c0: 23.98p / 24p)
STORED_REC_ADDR_820 = 0x01FDE30C  # mode 10 (0x820: 29.97p / 25p)
STORED_REC_ADDR_AE0 = 0x01FDF35C  # mode 22 (0xae0: S&Q HD 120fps slot -> col 2 59.94fps 3:2!)

W_HD, H_HD = 1920, 1280
MOVZ_W = lambda rd, imm: (0x52800000 | (imm << 5) | rd).to_bytes(4, "little")

DOM_CP = 0
DOM_CP_STORED = 1
DOM_AVCAM = 2
DOM_LIBMPR = 3
DOM_AVCAM_CODE = 4

GRP_REC  = 1
GRP_PB   = 2
GRP_SQ60 = 4


def diff_runs(base_addr: int, old_b: bytes, new_b: bytes, allowed_offsets=None, max_gap=4, max_len=32):
    assert len(old_b) == len(new_b)
    allow = set(allowed_offsets) if allowed_offsets is not None else None
    raw = []
    i = 0
    n = len(old_b)
    while i < n:
        if (allow is not None and i not in allow) or old_b[i] == new_b[i]:
            i += 1
            continue
        start = i
        while i < n and (allow is None or i in allow) and old_b[i] != new_b[i]:
            i += 1
        raw.append([start, i])

    merged = []
    for s, e in raw:
        if allow is None and merged and (s - merged[-1][1]) <= max_gap and (e - merged[-1][0]) <= max_len:
            merged[-1][1] = e
        else:
            merged.append([s, e])

    runs = []
    for s, e in merged:
        pos = s
        while pos < e:
            end = min(pos + max_len, e)
            runs.append((base_addr + pos, old_b[pos:end], new_b[pos:end]))
            pos = end
    return runs


def run_drvparam_ntsc(cp_bytes: bytes) -> bytes:
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    uc.mem_map(0x100000, 0x3000000)
    uc.mem_write(CP_BASE, cp_bytes)
    uc.reg_write(A.UC_ARM_REG_C1_C0_2, uc.reg_read(A.UC_ARM_REG_C1_C0_2) | (0xF << 20))
    uc.reg_write(A.UC_ARM_REG_FPEXC, 0x40000000)
    sp = 0x2300000
    stk_args = [0xc53830, 0xd46fa8, 0xc53b50, 0xc53fb0, 0xc54190, 0xc54550, 0xd46fac, 0xd4759c, 0xc54910, 0xc54b90, 0xd47b8c, 0xc54ff0, 0xd47dbc]
    uc.mem_write(sp, struct.pack(f"<{len(stk_args)}I", *stk_args))
    uc.reg_write(A.UC_ARM_REG_SP, sp)
    uc.reg_write(A.UC_ARM_REG_LR, 0x2410001)
    uc.reg_write(A.UC_ARM_REG_R0, 0x2440000)
    uc.reg_write(A.UC_ARM_REG_R1, 0x28)
    uc.reg_write(A.UC_ARM_REG_R2, 0xc53790)
    uc.reg_write(A.UC_ARM_REG_R3, 0x1fdd574)
    uc.emu_start(0x859266 | 1, 0x2410000, count=50000)
    uc.reg_write(A.UC_ARM_REG_SP, 0x2300000)
    uc.reg_write(A.UC_ARM_REG_LR, 0x2410001)
    uc.reg_write(A.UC_ARM_REG_R0, 0x2440000)
    uc.reg_write(A.UC_ARM_REG_R1, 0)
    uc.emu_start(0x859d64 | 1, 0x2410000, count=5000000)
    return bytes(uc.mem_read(0x1fdd574, 40 * 0x15c))


def main():
    cp_img = (DEV / "nflasha8_unpacked/cpapp-b.bin").read_bytes()
    av_img = (DEV / "nflasha3_unpacked/av-cam.bin").read_bytes()
    lm_img = (DEV / "nflasha15_unpacked/lib/libmpr.so").read_bytes()

    sites = []   # (dom, grp, addr, old_b, new_b, step)
    guards = []  # (dom, grp, addr, exp_b, step)

    def check_file(dom, addr, expected, label):
        if dom == DOM_CP:
            off = addr - CP_BASE
            assert cp_img[off:off + len(expected)] == expected, f"CP mismatch {hex(addr)} ({label})"
        elif dom in (DOM_AVCAM, DOM_AVCAM_CODE):
            assert av_img[addr:addr + len(expected)] == expected, f"av-cam mismatch {hex(addr)} ({label})"
        elif dom == DOM_LIBMPR:
            assert lm_img[addr:addr + len(expected)] == expected, f"libmpr mismatch {hex(addr)} ({label})"

    # =========================================================================
    # GROUP 1: GRP_REC — 3.8K Open Gate (23.98p, 25p, 29.97p) + S16
    # =========================================================================
    cp_rec = bytearray(cp_img)
    av_rec = bytearray(av_img)
    lm_rec = bytearray(lm_img)

    sq = json.loads((UP / "ogsq_fx3_v2.json").read_text())
    for p in sq["patches"]:
        addr = int(p["addr"], 16)
        ob, nb = bytes.fromhex(p["old"]), bytes.fromhex(p["new"])
        check_file(DOM_CP, addr, ob, f"ogsq_v2:{p['kind']}")
        cp_rec[addr - CP_BASE : addr - CP_BASE + len(nb)] = nb
    for mid, base_a in (("0x8c0", STORED_REC_ADDR_8C0), ("0x820", STORED_REC_ADDR_820)):
        sr = sq["stored_records"][mid]
        offs = [int(x, 16) for x in sr["offsets_that_differ"]]
        sr_old = bytes.fromhex(sr["ntsc"]["stock"])
        sr_new = bytes.fromhex(sr["ntsc"]["design"])
        for ra, ro, rn in diff_runs(base_a, sr_old, sr_new, offs, max_gap=0):
            sites.append((DOM_CP_STORED, GRP_REC, ra, ro, rn, f"L5v2-{mid}"))

    outsz = json.loads((DESIGNS / "outsz2560_fx3_v1.json").read_text())
    for g in outsz["guards"]:
        guards.append((DOM_CP, GRP_REC, int(g["ram_address"], 16), bytes.fromhex(g["bytes"]), "L16"))
    for s in outsz["sites"]:
        sites.append((DOM_CP, GRP_REC, int(s["ram_address"], 16), bytes.fromhex(s["old"]), bytes.fromhex(s["new"]), "L16"))

    for fname in ("ogfile2560_hs_s_fx3_v3.json", "ogfilesi2560_fx3_v2.json"):
        d = json.loads((UP / fname).read_text())
        for p in d["patches"]:
            addr = int(p["file_off"], 16)
            ob, nb = bytes.fromhex(p["old"]), bytes.fromhex(p["new"])
            if p["binary"] == "av-cam.bin":
                check_file(DOM_AVCAM, addr, ob, fname)
                av_rec[addr : addr + len(nb)] = nb
            else:
                check_file(DOM_LIBMPR, addr, ob, fname)
                lm_rec[addr : addr + len(nb)] = nb

    lcd = json.loads((DESIGNS / "lcd32dsq_fx3_v1.json").read_text())
    for g in lcd["guards"]:
        addr = int(g["ram_address"], 16)
        gb = bytes.fromhex(g["bytes"])
        check_file(DOM_CP, addr, gb, "S16-guard")
        guards.append((DOM_CP, GRP_REC, addr, gb, "S16"))
    for s in lcd["sites"]:
        addr = int(s["ram_address"], 16)
        ob, nb = bytes.fromhex(s["old"]), bytes.fromhex(s["new"])
        check_file(DOM_CP, addr, ob, "S16-site")
        cp_rec[addr - CP_BASE : addr - CP_BASE + len(nb)] = nb

    for ra, ro, rn in diff_runs(CP_BASE, cp_img, bytes(cp_rec), max_gap=2, max_len=32):
        sites.append((DOM_CP, GRP_REC, ra, ro, rn, "CP-REC"))
    for ra, ro, rn in diff_runs(0, av_img, bytes(av_rec), max_gap=2, max_len=32):
        sites.append((DOM_AVCAM, GRP_REC, ra, ro, rn, "AV-REC"))
    for ra, ro, rn in diff_runs(0, lm_img, bytes(lm_rec), max_gap=2, max_len=32):
        sites.append((DOM_LIBMPR, GRP_REC, ra, ro, rn, "LM-REC"))

    # =========================================================================
    # GROUP 4: GRP_SQ60 — Hardware-verified S&Q 60fps->24p Full-Frame 3:2 Open Gate (C9991.MP4!)
    # Completely isolated from GRP_REC (4K): 0x8c0/0x820/S16 stay 100% stock when SQ60 mode is active!
    # =========================================================================
    cp_sq = bytearray(cp_img)
    av_sq = bytearray(av_img)
    lm_sq = bytearray(lm_img)

    def copy_row(buf, tbl_base, stride, src_idx, dst_idx):
        s = tbl_base - CP_BASE + src_idx * stride
        d = tbl_base - CP_BASE + dst_idx * stride
        buf[d : d + stride] = cp_img[s : s + stride]

    copy_row(cp_sq, 0xc53538, 8,  5, 22)
    copy_row(cp_sq, 0xc53830, 20, 5, 22)
    copy_row(cp_sq, 0xc54b90, 28, 5, 22)
    copy_row(cp_sq, 0xd46fac, 38, 5, 22)
    copy_row(cp_sq, 0xd4759c, 38, 5, 22)
    copy_row(cp_sq, 0xd47b8c, 14, 5, 22)
    struct.pack_into("<I", cp_sq, 0xbfb208 - CP_BASE, 0x00020000)
    f2_ntsc = (39 << 16) | (157 << 8) | 1
    struct.pack_into("<6I", cp_sq, 0xc54190 - CP_BASE + 22 * 24, 273, 2198, f2_ntsc, 546, 1099, f2_ntsc)
    struct.pack_into("<6I", cp_sq, 0xc54550 - CP_BASE + 22 * 24, 288, 2500, 0, 576, 1250, 0)

    sr_stk_22 = run_drvparam_ntsc(cp_img)[22*0x15c : 23*0x15c]
    sr_new_22 = bytearray(run_drvparam_ntsc(bytes(cp_sq))[22*0x15c : 23*0x15c])
    assert (sr_new_22[6], sr_new_22[7]) == (2, 1)
    sr_new_22[6], sr_new_22[7] = 27, 16
    for ra, ro, rn in diff_runs(STORED_REC_ADDR_AE0, sr_stk_22, bytes(sr_new_22), max_gap=0):
        sites.append((DOM_CP_STORED, GRP_SQ60, ra, ro, rn, "SQ60-0xae0"))

    rec_base = 0xbb6c70 - CP_BASE
    rec_5020 = cp_img[0xbbe1a0 - CP_BASE : 0xbbe1a0 - CP_BASE + 0xbb8]
    rec = bytearray(cp_img[rec_base : rec_base + 0xbb8])
    for off in (0x006, 0x00e, 0x016, 0x02a, 0x032, 0x03a, 0x04e, 0x056, 0x05e, 0x066, 0x06e, 0x076,
                0x08a, 0x092, 0x09a, 0x0ae, 0x0b6, 0x0be, 0x0c6, 0x0ce, 0x0d6, 0x0de, 0x0e6, 0x0ee,
                0x0fe, 0x106, 0x10e, 0x116, 0x11e, 0x126, 0x12e, 0x136, 0x13e, 0x14a, 0x152, 0x15a,
                0x162, 0x16a, 0x172, 0x238, 0x384, 0x394, 0x39c, 0x3a0, 0x3fc, 0x404, 0x40c, 0x414,
                0x41c, 0x424, 0x42c, 0x430, 0x434, 0x438, 0x43c, 0x440, 0x448, 0x44c, 0x450, 0x48e,
                0x4c0, 0x4c8, 0x4d0, 0x4d8, 0x4e0, 0x4e8, 0x4f8, 0x4fc, 0x550, 0x558, 0x560, 0x564,
                0x568, 0x56c, 0x570, 0x582, 0x62c, 0x634, 0x63c, 0x644, 0x64c, 0x650, 0x658, 0x660,
                0x668, 0x6c8, 0x6d0, 0x6d8, 0x6dc, 0x6e0, 0x6e4, 0x70a, 0x71a, 0x724, 0x72c, 0x734,
                0x738, 0x73c, 0x752, 0x75e, 0x77c, 0x9dc, 0x9e4, 0x9ec, 0x9f4, 0x9fc, 0xa00, 0xa08,
                0xa10, 0xa18, 0xa7c, 0xa84, 0xa8c, 0xa94, 0xa9c, 0xaa0, 0xaa8, 0xab0, 0xab8, 0xb1c,
                0xb24, 0xb2c, 0xb34, 0xb3c, 0xb40, 0xb44, 0xb48, 0xb50, 0xb58):
        struct.pack_into("<H", rec, off, struct.unpack_from("<H", rec, off)[0] + 220)
    for off in (0x49c, 0x4ac, 0x4bc, 0x698, 0x6b4, 0x6bc, 0xa48, 0xa64, 0xa6c, 0xae8, 0xb04, 0xb0c, 0xb88, 0xba4, 0xbac):
        struct.pack_into("<H", rec, off, struct.unpack_from("<H", rec, off)[0] + 110)
    for off in (0x590, 0x594):
        struct.pack_into("<H", rec, off, 355)
    for off in (0x1e6, 0x1ee, 0x208, 0x210, 0x218, 0x290, 0x2a0, 0x2b6, 0x300, 0x30c, 0x310, 0x314, 0x318, 0x31c, 0x320, 0x32e, 0x95e):
        struct.pack_into("<H", rec, off, struct.unpack_from("<H", rec_5020, off)[0])
    for off in (0x17a, 0x182, 0x18a, 0x196, 0x19e, 0x1a6,
                0x780, 0x790, 0x798, 0x7a0, 0x7a8, 0x7b8, 0x7cc, 0x7d4, 0x7d8, 0x7dc, 0x7f0, 0x81a, 0x83a,
                0x844, 0x84c, 0x854, 0x85c, 0x86c, 0x880, 0x888, 0x88c, 0x890, 0x8a4, 0x8ce, 0x8ee, 0x932):
        struct.pack_into("<H", rec, off, struct.unpack_from("<H", rec, off)[0] + 200)
    for off in (0x1ae, 0x1b6, 0x1be, 0x1c6, 0x1ce, 0x1d6, 0x8f8, 0x900, 0x908, 0x90c, 0x910, 0x91a, 0x92e):
        struct.pack_into("<H", rec, off, struct.unpack_from("<H", rec, off)[0] + 50)
    cp_sq[rec_base : rec_base + 0xbb8] = rec

    guards.append((DOM_CP, GRP_SQ60, 0x013c31e0, struct.pack("<HHI", 1920, 1080, 0x043e), "SQ60-outsz-g0"))
    guards.append((DOM_CP, GRP_SQ60, 0x013c31ec, struct.pack("<I", 0x0295), "SQ60-outsz-g1"))
    guards.append((DOM_CP, GRP_SQ60, 0x013c31fc, struct.pack("<I", 0x04fa), "SQ60-outsz-g2"))
    sites.append((DOM_CP, GRP_SQ60, 0x013c31e8, struct.pack("<HH", 1920, 1080), struct.pack("<HH", W_HD, H_HD), "SQ60-outsz"))
    sites.append((DOM_CP, GRP_SQ60, 0x013c31f8, struct.pack("<HH", 1920, 1080), struct.pack("<HH", W_HD, H_HD), "SQ60-outsz-sq"))

    DESC = 0x395108
    PROFILES = ((0x3AD498, 373), (0x3C4A98, 316))
    prof_map = {}
    for base, cnt in PROFILES:
        for k in range(cnt):
            prof_map[struct.unpack_from("<I", av_img, base + k * 0x100 + 0x20)[0]] = base + k * 0x100
    seen_prof = set()
    for k in range(700):
        o = DESC + k * 0x90
        if o + 0x90 > len(av_img): break
        codec, f04, rc = struct.unpack_from("<3I", av_img, o)
        w, h = struct.unpack_from("<HH", av_img, o + 0x7E)
        if (w, h) != (1920, 1080) or codec not in (4, 0x18) or f04 not in (0, 240) or rc not in (0, 1, 2, 3, 5, 6, 8):
            continue
        po = prof_map.get(struct.unpack_from("<I", av_img, o + 0x28)[0])
        if not po: continue
        struct.pack_into("<H", av_sq, o + 0x80, H_HD)
        if po not in seen_prof:
            seen_prof.add(po)
            struct.pack_into("<H", av_sq, po + 6, H_HD)
            struct.pack_into("<I", av_sq, po + 0x38, H_HD)
            if struct.unpack_from("<H", av_img, po + 0x56)[0] == 544:
                struct.pack_into("<H", av_sq, po + 0x56, H_HD // 2)
            struct.pack_into("<H", av_sq, po + 0x90, H_HD)
            if av_sq[po + 0xA7] < 50:
                av_sq[po + 0xA7] = 50

    for comb in (1, 3, 6, 8, 10):
        off = 0x2CB108 + 0x18 * comb + 4
        assert struct.unpack_from("<HH", lm_img, off) == (1920, 1080)
        struct.pack_into("<HH", lm_sq, off, W_HD, H_HD)
    for off in (0x21FEFC, 0x220090):
        assert lm_img[off:off+4] == MOVZ_W(6, 1080)
        lm_sq[off:off+4] = MOVZ_W(6, H_HD)

    for ra, ro, rn in diff_runs(CP_BASE, cp_img, bytes(cp_sq), max_gap=2, max_len=32):
        sites.append((DOM_CP, GRP_SQ60, ra, ro, rn, "CP-SQ60"))
    for ra, ro, rn in diff_runs(0, av_img, bytes(av_sq), max_gap=2, max_len=32):
        sites.append((DOM_AVCAM, GRP_SQ60, ra, ro, rn, "AV-SQ60"))
    for ra, ro, rn in diff_runs(0, lm_img, bytes(lm_sq), max_gap=2, max_len=32):
        sites.append((DOM_LIBMPR, GRP_SQ60, ra, ro, rn, "LM-SQ60"))

    # =========================================================================
    # GROUP 2: GRP_PB — avdec32_fx3_v1 (in-camera 3:2 playback)
    # =========================================================================
    avdec32_code = [
        (0x1C6628, 0x11595149, 0x115E0149),
        (0x218AB4, 0x52808FA2, 0x52808F82),
        (0x218AC0, 0x52808FB4, 0x52808F94),
        (0x218B30, 0x52808FE2, 0x52808FC2),
        (0x218B3C, 0x52808FF5, 0x52808FD5),
        (0x21A2C8, 0x321F0BE8, 0x528001A8),
        (0x2381A0, 0x115952E9, 0x115E02E9),
        (0x238264, 0x115952E9, 0x115E02E9),
        (0x2385EC, 0x1159514A, 0x115E014A),
        (0x23BAD0, 0x11595309, 0x115E0309),
        (0x23D878, 0xAA1703E0, 0x14000017),
    ]
    for off, stock_w, new_w in avdec32_code:
        old_b, new_b = struct.pack("<I", stock_w), struct.pack("<I", new_w)
        check_file(DOM_AVCAM_CODE, off, old_b, "avdec32-code")
        sites.append((DOM_AVCAM_CODE, GRP_PB, off, old_b, new_b, "AVDEC32"))
    for goff, glen in [(0xBF8E74, 12), (0xBF8E80, 16), (0xBF8E90, 16), (0xBF8EA0, 12)]:
        guards.append((DOM_AVCAM, GRP_PB, goff, av_img[goff:goff + glen], "AVDEC32-guard"))
    d_old, d_new = struct.pack("<I", 0x08701000), struct.pack("<I", 0x10E01E0A)
    check_file(DOM_AVCAM, 0xBF8E70, d_old, "avdec32-data")
    sites.append((DOM_AVCAM, GRP_PB, 0xBF8E70, d_old, d_new, "AVDEC32"))

    # Strict disjointness check across ALL 3 groups (GRP_REC, GRP_SQ60, GRP_PB)!
    seen = {}
    for dom, grp, addr, old_b, new_b, step in sites:
        norm_dom = DOM_AVCAM if dom == DOM_AVCAM_CODE else dom
        for off in range(len(old_b)):
            key = (norm_dom, addr + off)
            assert key not in seen, f"OVERLAP between {seen[key]} and ({step}, grp={grp}) at dom={dom} addr={hex(addr+off)}!"
            seen[key] = (step, grp)

    pool = bytearray()
    def put(b: bytes) -> int:
        idx = pool.find(b)
        if idx >= 0: return idx
        off = len(pool); pool.extend(b); return off

    guard_rows = [(dom, grp, addr, len(exp_b), put(exp_b), step) for dom, grp, addr, exp_b, step in guards]
    site_rows  = [(dom, grp, addr, len(old_b), put(old_b), put(new_b), step) for dom, grp, addr, old_b, new_b, step in sites]

    lines = [
        "/* Auto-generated by emu/gen_sites.py (v3.3: disjoint GRP_REC 4K + GRP_SQ60 60->24p + GRP_PB 3:2 playback) */",
        "#ifndef FX3_SITES_H",
        "#define FX3_SITES_H",
        "#include <stdint.h>",
        "",
        "enum { DOM_CP = 0, DOM_CP_STORED = 1, DOM_AVCAM = 2, DOM_LIBMPR = 3, DOM_AVCAM_CODE = 4 };",
        "enum { GRP_REC = 1, GRP_PB = 2, GRP_SQ60 = 4 };",
        f"#define FX3_STORED_REC_ADDR 0x{STORED_REC_ADDR_8C0:08x}u",
        f"#define FX3_STORED_REC_820  0x{STORED_REC_ADDR_820:08x}u",
        f"#define FX3_STORED_REC_AE0  0x{STORED_REC_ADDR_AE0:08x}u",
        f"#define FX3_GUARD_COUNT {len(guard_rows)}u",
        f"#define FX3_SITE_COUNT  {len(site_rows)}u",
        "",
        "struct fx3_guard { uint8_t dom; uint8_t grp; uint8_t len; uint8_t _pad; uint16_t off; uint16_t _pad2; uint32_t addr; };",
        "struct fx3_site  { uint8_t dom; uint8_t grp; uint8_t len; uint8_t _pad; uint16_t old_off; uint16_t new_off; uint32_t addr; };",
        "",
        f"static const uint8_t FX3_POOL[{len(pool)}] = {{",
    ]
    for i in range(0, len(pool), 16):
        lines.append("    " + ", ".join(f"0x{b:02x}" for b in pool[i:i + 16]) + ",")
    lines.append("};")
    lines.append("")
    lines.append(f"static const struct fx3_guard FX3_GUARDS[{len(guard_rows)}] = {{")
    for dom, grp, addr, ln, off, step in guard_rows:
        lines.append(f"    {{ {dom}, {grp}, {ln}, 0, {off}, 0, 0x{addr:08x}u }}, /* {step} */")
    lines.append("};")
    lines.append("")
    lines.append(f"static const struct fx3_site FX3_SITES[{len(site_rows)}] = {{")
    for dom, grp, addr, ln, oo, no, step in site_rows:
        lines.append(f"    {{ {dom}, {grp}, {ln}, 0, {oo}, {no}, 0x{addr:08x}u }}, /* {step} */")
    lines.append("};")
    lines.append("#endif")
    (OUT / "fx3_sites.h").write_text("\n".join(lines) + "\n")
    n_rec = sum(1 for s in sites if s[1] == GRP_REC)
    n_sq  = sum(1 for s in sites if s[1] == GRP_SQ60)
    n_pb  = sum(1 for s in sites if s[1] == GRP_PB)
    print(f"Wrote fx3_sites.h (v3.3): {len(site_rows)} sites (REC={n_rec}, SQ60={n_sq}, PB={n_pb}), {len(guard_rows)} guards, pool={len(pool):,} B")


if __name__ == "__main__":
    main()
