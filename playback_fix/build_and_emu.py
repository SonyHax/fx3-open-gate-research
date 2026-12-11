#!/usr/bin/env python3
"""Build + Unicorn-emulate `avdec32_fx3_v1`:
Full RAM-only in-camera playback fix for FX3 7.02 3840x2560 (3:2) 10-bit clips.

Combines:
  - Athiril's P29 (`avdec8k_fx3_v1`): 4 code words in page 0x218000 (0x47d/0x47f -> 0x47c/0x47e)
    + 1 data word at 0xbf8e70 (4096x2160 -> 7690x4320) so Imola opens the 8K decode channel.
  - Our 7-word YC buffer fix across 5 code pages (0x21a000, 0x23d000, 0x238000, 0x23b000, 0x1c6000):
      1. 0x21a2c8: 10-bit decode OutputFormat 14 (6/4 = 14.06 MB) -> 13 (5/4 EBC = 12.29 MB)
      2. 0x23d878: 10-bit PLAY_PROPERTY_NOTIFY ycCompress 6 -> 5 (matching OutputFormat 13)
      3-6. 0x2381a0, 0x238264, 0x2385ec, 0x23bad0: raise 4K->8K pixel threshold from 4096*2160+1
           (8,847,361) to 10,076,161 (> 3840*2560 = 9,830,400) so imola_dec_state uses 0x369
           (12 units x 13.27 MB) instead of starved 0x498 (1 Main + 2 Coproc).
      7. 0x1c6628: raise the same pixel threshold in vdt_flow_pcie_read_image so PCIe display uses
           0x488 (7 units x 13.27 MB) instead of starved 0x489 (2 units).
    8-bit clips remain 100% untouched (OutputFormat 10, ycCompress 6).
"""
import hashlib
import os
import struct
import sys
import subprocess
from pathlib import Path

from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM
import unicorn.arm64_const as A

HERE = Path(__file__).resolve().parent
AVCAM_PATH = Path(os.environ.get("FX3_UNPACKED_DIR", Path(__file__).resolve().parent.parent / "unpacked/firmware.tar_unpacked/0700_part_image/dev")) / "nflasha3_unpacked/av-cam.bin"
KIT_READCHECK = Path(os.environ.get("FX3_KIT_DIR", Path(__file__).resolve().parent.parent.parent / "fx3-open-gate-test")) / "windows/tools/camera_tests/CT6_memory_read_check/helper/readcheck.c"
ZIGPY = Path(sys.executable)
KVA = 0xFFFFFFC001000000
WANT_SHA_PREFIX = "0cb7e03a59b4ec3d"

# (file_off, stock_u32, patched_u32, description)
CODE_SITES = [
    # P29 (avdec8k_fx3_v1) — page 0x218000
    (0x218AB4, 0x52808FA2, 0x52808F82, "alloc1 id 0x47d -> 0x47c (8K decode mem 536 MB)"),
    (0x218AC0, 0x52808FB4, 0x52808F94, "alloc1 log copy 0x47d -> 0x47c"),
    (0x218B30, 0x52808FE2, 0x52808FC2, "alloc2 id 0x47f -> 0x47e (8K ES mem 135 MB)"),
    (0x218B3C, 0x52808FF5, 0x52808FD5, "alloc2 log copy 0x47f -> 0x47e"),
    # YC 5/4 EBC + 4K pool fix — 5 pages
    (0x21A2C8, 0x321F0BE8, 0x528001A8, "10-bit OutputFormat 14 (6/4) -> 13 (5/4 EBC = 12.29 MB)"),
    (0x23D878, 0xAA1703E0, 0x14000017, "10-bit PLAY_PROPERTY_NOTIFY b 0x23d8d4 (ycCompress = 5)"),
    (0x2381A0, 0x115952E9, 0x115E02E9, "imola_dec_state extent_info cutoff 4096*2160+1 -> 10,076,161 (0x369)"),
    (0x238264, 0x115952E9, 0x115E02E9, "imola_dec_state extent_info log cutoff -> 10,076,161 (0x369)"),
    (0x2385EC, 0x1159514A, 0x115E014A, "imola_dec_state helper cutoff -> 10,076,161 (0x369)"),
    (0x23BAD0, 0x11595309, 0x115E0309, "imola_dec_state yc_unit_type cutoff -> 10,076,161 (0x369)"),
    (0x1C6628, 0x11595149, 0x115E0149, "vdt_flow_pcie_read_image cutoff -> 10,076,160 (0x488)"),
]

DATA_PAGE = 0xBF8000
DATA_SITE = (0xBF8E70, 0x08701000, 0x10E01E0A, "decode table row 0: 4096x2160 -> 7690x4320")


def verify_and_patch(av: bytes) -> bytearray:
    sha = hashlib.sha256(av).hexdigest()
    assert sha.startswith(WANT_SHA_PREFIX), f"Unexpected av-cam.bin SHA: {sha}"
    patched = bytearray(av)
    for off, stock, new, desc in CODE_SITES:
        got = struct.unpack_from("<I", av, off)[0]
        assert got == stock, f"Code mismatch @0x{off:06x}: got 0x{got:08x}, want 0x{stock:08x} ({desc})"
        struct.pack_into("<I", patched, off, new)
    doff, dstock, dnew, ddesc = DATA_SITE
    dgot = struct.unpack_from("<I", av, doff)[0]
    assert dgot == dstock, f"Data mismatch @0x{doff:06x}: got 0x{dgot:08x}, want 0x{dstock:08x} ({ddesc})"
    struct.pack_into("<I", patched, doff, dnew)
    print(f"PASS  Verified all {len(CODE_SITES)} code sites + 1 data site against FX3 7.02 av-cam.bin ({sha[:16]}...)")
    return patched


def emulate_patched(av_stock: bytes, av_patched: bytearray):
    """Run real FX3 7.02 ARM64 machine code from av-cam.bin in Unicorn to verify all patched paths."""
    BASE = 0x01000000  # map av-cam.bin at low address matching low 24 bits? No, map at real KVA!
    # Unicorn supports 64-bit VAs if page-aligned; let's use 0x10000000 + offset for PC-relative code,
    # Wait: ADRP is PC-relative so ANY 4KB-aligned base works identically!
    BASE = 0x40000000
    SIZE = (len(av_patched) + 0xFFF) & ~0xFFF
    STACK = 0x70000000
    SCRATCH = 0x71000000

    mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    mu.mem_map(BASE, SIZE)
    mu.mem_write(BASE, bytes(av_patched))
    mu.mem_map(STACK, 0x20000)
    mu.mem_map(SCRATCH, 0x100000)

    def reset_regs():
        mu.reg_write(A.UC_ARM64_REG_SP, STACK + 0x10000)
        mu.mem_write(SCRATCH, b"\x00" * 0x10000)

    # Test 1: yc_unit_type helper at 0x2385c0(x0=obj, w1=w, w2=h) -> w0=unit_type, [obj+0x56f44]=max_bufs
    OBJ = SCRATCH
    for w, h, want_id, want_bufs in [
        (1920, 1080, 0x36A, 20),
        (3840, 2160, 0x369, 15),
        (4096, 2160, 0x369, 15),
        (3840, 2560, 0x369, 15),  # THE FIX! Previously returned 0x498 (8 bufs, only 1 in FX3 DmmCfg!)
        (7680, 4320, 0x498, 8),
    ]:
        reset_regs()
        mu.reg_write(A.UC_ARM64_REG_X0, OBJ)
        mu.reg_write(A.UC_ARM64_REG_W1, w)
        mu.reg_write(A.UC_ARM64_REG_W2, h)
        mu.reg_write(A.UC_ARM64_REG_LR, BASE + 0x4)
        mu.emu_start(BASE + 0x2385C0, BASE + 0x238610)
        got_id = mu.reg_read(A.UC_ARM64_REG_W0)
        got_bufs = struct.unpack("<I", mu.mem_read(OBJ + 0x56F44, 4))[0]
        assert (got_id, got_bufs) == (want_id, want_bufs), f"yc_unit({w}x{h}): got ({hex(got_id)}, {got_bufs}), want ({hex(want_id)}, {want_bufs})"
    print("PASS  Unicorn test 1: imola_dec_state yc_unit_type(3840x2560) -> 0x369 (15 bufs); 2K=0x36a, 4K=0x369, 8K=0x498")

    # Test 2: live yc_unit_type path at 0x23bab8..0x23bb08 (w22=w, w23=h, w24=0x21c001)
    for w, h, want_id, want_bufs in [(3840, 2560, 0x369, 15), (3840, 2160, 0x369, 15), (7680, 4320, 0x498, 8)]:
        reset_regs()
        mu.reg_write(A.UC_ARM64_REG_X19, OBJ)
        mu.reg_write(A.UC_ARM64_REG_W22, w)
        mu.reg_write(A.UC_ARM64_REG_W23, h)
        mu.reg_write(A.UC_ARM64_REG_W24, 0x21C001)
        mu.emu_start(BASE + 0x23BAB8, BASE + 0x23BB08)
        got_id = struct.unpack("<I", mu.mem_read(OBJ + 0x56668, 4))[0]
        got_bufs = struct.unpack("<I", mu.mem_read(OBJ + 0x56F44, 4))[0]
        assert (got_id, got_bufs) == (want_id, want_bufs), f"live yc_unit({w}x{h}): got ({hex(got_id)}, {got_bufs})"
    print("PASS  Unicorn test 2: imola_dec_state live 0x23bab8(3840x2560) -> 0x369 (15 bufs)")

    # Test 3: vdt_flow_pcie_read_image at 0x1c6610..0x1c6648 ([x19+#822]=w, [x19+#824]=h -> [x25+#84]=unit_type)
    for w, h, want_id in [(1920, 1080, 0x487), (3840, 2160, 0x488), (3840, 2560, 0x488), (7680, 4320, 0x489)]:
        reset_regs()
        x19, x25 = SCRATCH, SCRATCH + 0x1000
        mu.mem_write(x19 + 822, struct.pack("<HH", w, h))
        mu.reg_write(A.UC_ARM64_REG_X19, x19)
        mu.reg_write(A.UC_ARM64_REG_X25, x25)
        mu.emu_start(BASE + 0x1C6610, BASE + 0x1C6648)
        got_id = struct.unpack("<I", mu.mem_read(x25 + 84, 4))[0]
        assert got_id == want_id, f"RDIMG({w}x{h}): got {hex(got_id)}, want {hex(want_id)}"
    print("PASS  Unicorn test 3: vdt_flow_pcie_read_image(3840x2560) -> 0x488 (7 units); 2K=0x487, 4K=0x488, 8K=0x489")

    # Test 4: imola_common_api_dec_handler OutputFormat at 0x21a244..0x21a2d0
    for bit_depth, w, h, want_fmt in [
        (0, 3840, 2160, 10),  # 8-bit 4K -> 10 (unchanged)
        (0, 3840, 2560, 10),  # 8-bit 3:2 -> 10 (unchanged)
        (1, 3840, 2160, 13),  # 10-bit 4K -> 13 (5/4 EBC)
        (1, 3840, 2560, 13),  # 10-bit 3:2 -> 13 (5/4 EBC = 12.29 MB!)
        (1, 7680, 4320, 13),  # 10-bit 8K -> 13
    ]:
        reset_regs()
        x21, x22, x23 = SCRATCH, SCRATCH + 0x200, SCRATCH + 0x400
        mu.mem_write(x21 + 16, struct.pack("<Q", x23))
        mu.mem_write(x23 + 72, struct.pack("<I", bit_depth))
        mu.mem_write(x23 + 92, struct.pack("<HH", w, h))
        mu.reg_write(A.UC_ARM64_REG_X21, x21)
        mu.reg_write(A.UC_ARM64_REG_X22, x22)
        mu.reg_write(A.UC_ARM64_REG_X23, x23)
        mu.emu_start(BASE + 0x21A244, BASE + 0x21A2D0)
        got_fmt = mu.mem_read(x22 + 41, 1)[0]
        assert got_fmt == want_fmt, f"OutputFormat(bd={bit_depth}, {w}x{h}): got {got_fmt}, want {want_fmt}"
    print("PASS  Unicorn test 4: OutputFormat: 10-bit 3840x2560 -> 13 (5/4 EBC); 8-bit stays 10")

    # Test 5: PLAY_PROPERTY_NOTIFY ycCompress at 0x23d858..0x23d8dc (skip bl at 0x23d868 by starting at 0x23d86c after setting x0)
    for bit_depth, want_comp in [(0, 6), (1, 5)]:
        reset_regs()
        x0, x25 = SCRATCH, SCRATCH + 0x200
        mu.mem_write(x0 + 72, struct.pack("<I", bit_depth))
        mu.mem_write(x25 + 40, bytes([6]))  # initial 6 written at 0x23d860
        mu.reg_write(A.UC_ARM64_REG_X0, x0)
        mu.reg_write(A.UC_ARM64_REG_X25, x25)
        mu.emu_start(BASE + 0x23D86C, BASE + 0x23D8DC)
        got_comp = mu.mem_read(x25 + 40, 1)[0]
        assert got_comp == want_comp, f"ycCompress(bd={bit_depth}): got {got_comp}, want {want_comp}"
    print("PASS  Unicorn test 5: PLAY_PROPERTY_NOTIFY ycCompress: 10-bit -> 5 (5/4); 8-bit stays 6")

    # Test 6: Buffer size calculations in BOTH exec_dec_fmc_tx (0x23fb0c) AND RDIMG (0x1c6994)
    # 0x23fb0c(x0=obj, w1=fmt=13, w2=width=3840) -> top_fld_buf_width (note calls align helper at 0x23fb58+244788)
    reset_regs()
    mu.reg_write(A.UC_ARM64_REG_X0, SCRATCH)
    mu.reg_write(A.UC_ARM64_REG_W1, 13)
    mu.reg_write(A.UC_ARM64_REG_W2, 3840)
    mu.reg_write(A.UC_ARM64_REG_LR, BASE + 0x23FBC8)
    mu.emu_start(BASE + 0x23FB0C, BASE + 0x23FBC8)
    stride = mu.reg_read(A.UC_ARM64_REG_W0)
    frame_bytes = stride * 2560
    assert stride == 4800 and (stride & 0xF) == 0 and frame_bytes == 12_288_000 <= 13_271_040
    # RDIMG size calc at 0x1c6994(x0=flow): [x0+598]=w, [x0+600]=h, [x0+584]=ycCompress=5, [x0+585]=depth=1
    reset_regs()
    mu.mem_write(SCRATCH + 584, bytes([5, 1]))
    mu.mem_write(SCRATCH + 598, struct.pack("<HH", 3840, 2560))
    mu.reg_write(A.UC_ARM64_REG_X0, SCRATCH)
    mu.reg_write(A.UC_ARM64_REG_LR, BASE + 0x1C6A18)
    mu.emu_start(BASE + 0x1C6994, BASE + 0x1C6A14)
    rdimg_bytes = mu.reg_read(A.UC_ARM64_REG_W0)
    assert rdimg_bytes == 12_288_000 <= 13_271_040
    print(f"PASS  Unicorn test 6: exec_dec_fmc_tx stride={stride} ({frame_bytes:,} B) & RDIMG={rdimg_bytes:,} B <= 0x369/0x488 (13,271,040 B)!")


def generate_header_and_build(av: bytes):
    # Group code sites by 4KB page
    pages = {}
    for off, stock, new, desc in CODE_SITES:
        pg = off & ~0xFFF
        pages.setdefault(pg, []).append((off, stock, new, desc))
    page_list = sorted(pages.items())

    # Emit expected_ad_avdec32_fx3_v1.h
    lines = [
        "/* Generated by playback_fix/build_and_emu.py for FX3 7.02 (avdec32_fx3_v1). */",
        '#define AD_DESIGN "avdec32_fx3_v1"',
        f"#define AD_KVA 0x{KVA:016x}UL",
        f"#define AD_DATA_PAGE 0x{DATA_PAGE:x}UL",
        "#define AD_ALIGN 0x200000UL",
        f"#define AD_NPAGES {len(page_list)}U",
        "struct ad_site { u32 off; u8 len; u8 kind; u8 stock[16]; u8 changed[16]; };",
        "struct ad_cpage { u32 page; u32 start; u32 count; };",
        "static const struct ad_site ad_code[] = {",
    ]
    cpage_meta = []
    idx = 0
    for pg, sites in page_list:
        cpage_meta.append((pg, idx, len(sites)))
        for off, stock, new, desc in sites:
            sb = struct.pack("<I", stock) + b"\x00" * 12
            nb = struct.pack("<I", new) + b"\x00" * 12
            shex = ", ".join(f"0x{b:02x}" for b in sb)
            nhex = ", ".join(f"0x{b:02x}" for b in nb)
            lines.append(f"    {{ 0x{off:06x}, 4, 1, {{ {shex} }}, {{ {nhex} }} }}, /* {desc} */")
            idx += 1
    lines.append("};")
    lines.append("static const struct ad_cpage ad_cpages[AD_NPAGES] = {")
    for pg, st, cnt in cpage_meta:
        lines.append(f"    {{ 0x{pg:06x}, {st}, {cnt} }},")
    lines.append("};")

    # Data table: same exact row 0 site + 4 stock guards from P29
    doff, dstock, dnew, _ = DATA_SITE
    dsb = struct.pack("<I", dstock) + b"\x00" * 12
    dnb = struct.pack("<I", dnew) + b"\x00" * 12
    lines.append("static const struct ad_site ad_data[] = {")
    lines.append("    { 0x%06x, 4, 1, { %s }, { %s } }," % (
        doff, ", ".join(f"0x{b:02x}" for b in dsb), ", ".join(f"0x{b:02x}" for b in dnb)))
    for goff, glen in [(0xBF8E74, 12), (0xBF8E80, 16), (0xBF8E90, 16), (0xBF8EA0, 12)]:
        gb = av[goff:goff + glen] + b"\x00" * (16 - glen)
        lines.append("    { 0x%06x, %d, 0, { %s }, { 0 } }," % (goff, glen, ", ".join(f"0x{b:02x}" for b in gb)))
    lines.append("};")

    # Full 4KB stock bytes for each of the 6 code pages
    lines.append("static const u8 ad_code_files[AD_NPAGES][4096] = {")
    for pg, _ in page_list:
        blob = av[pg:pg + 4096]
        lines.append("    {")
        for r in range(0, 4096, 16):
            lines.append("        " + ", ".join(f"0x{b:02x}" for b in blob[r:r + 16]) + ",")
        lines.append("    },")
    lines.append("};")
    hdr = HERE / "expected_ad_avdec32_fx3_v1.h"
    hdr.write_text("\n".join(lines) + "\n", encoding="utf8")

    # Build a multi-page variant of readcheck.c (strictly inside playback_fix/) reusing Athiril's exact
    # ad_map_code / ad_ctr / ad_kview / ad_sync primitives!
    rc = KIT_READCHECK.read_text(encoding="utf8")
    i0 = rc.index("#if LEVEL == 29 || LEVEL == 30")
    i1 = rc.index("/* ------------------------------------------------------------------ levels 23 to 25:")
    multi_ad = r'''#if LEVEL == 29 || LEVEL == 30
#ifndef AD_H
#error "levels 29 and 30 need -DAD_H"
#endif
#include AD_H
#if LEVEL == 29
#define AD_VERB "apply"
#define AD_FROM(e) ((e)->stock)
#define AD_TO(e)   ((e)->changed)
#else
#define AD_VERB "put back"
#define AD_FROM(e) ((e)->changed)
#define AD_TO(e)   ((e)->stock)
#endif
#define AD_PAGE 4096UL
#define AD_NC (sizeof ad_code / sizeof ad_code[0])
#define AD_ND (sizeof ad_data / sizeof ad_data[0])
#define F_RDWR (2)
#define NR_pread64 67

static int ad_eq(const u8 *a, const volatile u8 *b, u64 n)
{
    for (u64 i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static void ad_putx(u64 v)
{
    u8 b[8]; int i = 7;
    for (int k = 0; k < 8; k++) b[k] = (u8)(v >> (8 * (7 - k)));
    for (int k = 0; k < 7; k++) if (b[k]) { i = k; break; }
    puts_("0x"); puthex(b + i, (u64)(8 - i));
}
static u64 ad_ctr(void) { u64 v; __asm__ volatile("mrs %0, ctr_el0" : "=r"(v)); return v; }
static int ad_kview(int fd, u64 phys, u8 *buf, u64 n)
{
    i64 r = sc(NR_pread64, fd, (i64)buf, (i64)n, (i64)phys, 0, 0);
    return r == (i64)n;
}
__attribute__((noinline)) static i64 ad_map_code(int fd, u64 va, u64 code_page)
{
    i64 r = sc(NR_mmap, (i64)va, (i64)AD_PAGE, 3, 0x11 /* MAP_SHARED | MAP_FIXED */, fd, (i64)((u64)AVCAM_PHYS + code_page));
    return (r < 0 && r > -4096) ? -1 : r;
}
static void ad_sync_page(const volatile u8 *code, u32 p)
{
    u64 page = ad_cpages[p].page;
    u32 st = ad_cpages[p].start, cnt = ad_cpages[p].count;
    for (u32 i = 0; i < cnt; i++) {
        u64 a = (u64)(code + (ad_code[st + i].off - page));
        __asm__ volatile("dc cvau, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb ish" ::: "memory");
    for (u32 i = 0; i < cnt; i++) {
        u64 a = (u64)(code + (ad_code[st + i].off - page));
        __asm__ volatile("ic ivau, %0" :: "r"(a) : "memory");
    }
    __asm__ volatile("dsb ish\nisb" ::: "memory");
}
static u8 ad_do_c[AD_NC], ad_do_d[AD_ND], ad_kpage[AD_PAGE];
static int ad_refuse(const char *tag, u64 off, const char *why)
{
    puts_("!! "); puts_(tag); puts_(" "); ad_putx(off); puts_(": "); puts_(why); puts_("; nothing is written\n");
    return 0;
}
static int ad_pass1_code(u32 p, const volatile u8 *mem, int fd, u32 *n_todo)
{
    u64 page = ad_cpages[p].page;
    u32 st = ad_cpages[p].start, cnt = ad_cpages[p].count;
    if (!ad_kview(fd, (u64)AVCAM_PHYS + page, ad_kpage, AD_PAGE)) return ad_refuse("code", page, "kview failed");
    for (u64 k = 0; k < AD_PAGE; k++) {
        int in_site = 0;
        if (mem[k] != ad_kpage[k]) return ad_refuse("code", page + k, "kview differs from mapping");
        for (u32 i = 0; i < cnt; i++) if (page + k >= ad_code[st + i].off && page + k < ad_code[st + i].off + 4) in_site = 1;
        if (!in_site && ad_kpage[k] != ad_code_files[p][k]) return ad_refuse("code", page + k, "is not as in the file");
    }
    for (u32 i = 0; i < cnt; i++) {
        const struct ad_site *e = &ad_code[st + i];
        ad_do_c[st + i] = 0;
        if (ad_eq(AD_FROM(e), mem + (e->off - page), 4)) { ad_do_c[st + i] = 1; (*n_todo)++; puts_("code site "); ad_putx(e->off); puts_(": as expected\n"); }
        else if (ad_eq(AD_TO(e), mem + (e->off - page), 4)) { puts_("code site "); ad_putx(e->off); puts_(": already holds target\n"); }
        else return ad_refuse("code", e->off, "holds neither set of bytes");
    }
    return 1;
}
static int ad_pass1_data(const volatile u8 *mem, int fd, u32 *n_todo)
{
    for (u64 i = 0; i < AD_ND; i++) {
        const struct ad_site *e = &ad_data[i];
        u8 kv[16];
        ad_do_d[i] = 0;
        if (!ad_kview(fd, (u64)AVCAM_PHYS + e->off, kv, e->len)) return ad_refuse("data", e->off, "kview failed");
        if (!ad_eq(kv, mem + (e->off - AD_DATA_PAGE), e->len)) return ad_refuse("data", e->off, "kview differs");
        if (!e->kind) { if (!ad_eq(e->stock, mem + (e->off - AD_DATA_PAGE), e->len)) return ad_refuse("data", e->off, "guard mismatch"); continue; }
        if (ad_eq(AD_FROM(e), mem + (e->off - AD_DATA_PAGE), 4)) { ad_do_d[i] = 1; (*n_todo)++; puts_("data site "); ad_putx(e->off); puts_(": as expected\n"); }
        else if (ad_eq(AD_TO(e), mem + (e->off - AD_DATA_PAGE), 4)) { puts_("data site "); ad_putx(e->off); puts_(": already holds target\n"); }
        else return ad_refuse("data", e->off, "holds neither set of bytes");
    }
    return 1;
}
static u32 ad_w32(const u8 *b) { return (u32)b[0] | (u32)b[1] << 8 | (u32)b[2] << 16 | (u32)b[3] << 24; }
static int ad_is(const volatile u8 *mem, u64 page, int fd, const struct ad_site *e, const u8 *bytes)
{
    u8 kv[4];
    return ad_eq(bytes, mem + (e->off - page), 4) && ad_kview(fd, (u64)AVCAM_PHYS + e->off, kv, 4) && ad_eq(bytes, kv, 4);
}
static int ad_write_slice(const char *tag, const struct ad_site *t, u32 st, u32 cnt, u8 *todo, volatile u8 *mem, u64 page, int fd)
{
    for (u32 i = 0; i < cnt; i++) {
        const struct ad_site *e = &t[st + i];
        if (todo[st + i] != 1) continue;
        todo[st + i] = 2;
        *(volatile u32 *)(mem + (e->off - page)) = ad_w32(AD_TO(e));
        if (!ad_is(mem, page, fd, e, AD_TO(e))) { puts_("!! "); puts_(tag); puts_(" write verify failed "); ad_putx(e->off); puts_("\n"); return 0; }
        puts_(tag); puts_(" site "); ad_putx(e->off); puts_(": written and read back\n");
    }
    return 1;
}
static int ad_undo_slice(const char *tag, const struct ad_site *t, u32 st, u32 cnt, const u8 *todo, volatile u8 *mem, u64 page, int fd)
{
    int ok = 1;
    for (u32 i = 0; i < cnt; i++) {
        const struct ad_site *e = &t[st + i];
        if (todo[st + i] != 2) continue;
        *(volatile u32 *)(mem + (e->off - page)) = ad_w32(AD_FROM(e));
        if (ad_is(mem, page, fd, e, AD_FROM(e))) { puts_("undo "); puts_(tag); puts_(" site "); ad_putx(e->off); puts_(": put back\n"); }
        else { puts_("!! undo "); puts_(tag); puts_(" site "); ad_putx(e->off); puts_(": NOT put back\n"); ok = 0; }
    }
    return ok;
}
static void level29(void)
{
    puts_("== level " RC_STR(LEVEL) ": " AD_VERB " av-cam.bin multi-page sites of " AD_DESIGN "\n");
    u64 ctr = ad_ctr();
    u32 l1ip = (u32)(ctr >> 14) & 3;
    puts_("CTR_EL0 "); ad_putx(ctr); puts_(l1ip == 3 ? ": PIPT\n" : l1ip == 2 ? ": VIPT\n" : ": unsupported\n");
    if (l1ip < 2) { puts_("!! unsupported icache; nothing is written\n"); return; }
    i64 fd = sys_open(TEST_ROOT "/dev/mem", F_RDWR, 0);
    if (fd < 0) { puts_("!! /dev/mem open failed; nothing is written\n"); return; }
    i64 res[AD_NPAGES], cmap[AD_NPAGES];
    for (u32 p = 0; p < AD_NPAGES; p++) { res[p] = -1; cmap[p] = -1; }
    i64 d = -1;
    int mapped = 1;
    for (u32 p = 0; p < AD_NPAGES; p++) {
        res[p] = sc(NR_mmap, 0, (i64)(AD_ALIGN + AD_PAGE), 0, 0x22, -1, 0);
        if (res[p] < 0 && res[p] > -4096) { res[p] = -1; mapped = 0; break; }
        u64 want = (AD_KVA + ad_cpages[p].page) & (AD_ALIGN - 1);
        u64 va = (u64)res[p] + ((want - (u64)res[p]) & (AD_ALIGN - 1));
        cmap[p] = ad_map_code((int)fd, va, ad_cpages[p].page);
        if (cmap[p] == -1 || (u64)cmap[p] != va || (((u64)cmap[p] ^ (AD_KVA + ad_cpages[p].page)) & (AD_ALIGN - 1))) { mapped = 0; break; }
    }
    if (mapped) d = sys_mmap_rw((int)fd, AD_PAGE, (u64)AVCAM_PHYS + AD_DATA_PAGE);
    if (!mapped || d == -1) { puts_("!! mapping failed; nothing is written\n"); goto cleanup; }
    u32 n_todo = 0;
    for (u32 p = 0; p < AD_NPAGES; p++) if (!ad_pass1_code(p, (const volatile u8 *)cmap[p], (int)fd, &n_todo)) goto cleanup;
    if (!ad_pass1_data((const volatile u8 *)d, (int)fd, &n_todo)) goto cleanup;
    puts_("checks passed: all 6 code pages + data guards match FX3 7.02\n");
    for (u32 p = 0; p < AD_NPAGES; p++) ad_sync_page((const volatile u8 *)cmap[p], p);
    puts_("cache maintenance probe passed on all 6 code pages\n");
    if (!n_todo) { puts_("NOTHING TO DO: every site already holds the target bytes (" AD_VERB ")\n"); goto cleanup; }
    int ok = 1;
#if LEVEL == 29
    for (u32 p = 0; p < AD_NPAGES && ok; p++) {
        ok = ad_write_slice("code", ad_code, ad_cpages[p].start, ad_cpages[p].count, ad_do_c, (volatile u8 *)cmap[p], ad_cpages[p].page, (int)fd);
        ad_sync_page((const volatile u8 *)cmap[p], p);
    }
    if (ok) ok = ad_write_slice("data", ad_data, 0, (u32)AD_ND, ad_do_d, (volatile u8 *)d, AD_DATA_PAGE, (int)fd);
#else
    ok = ad_write_slice("data", ad_data, 0, (u32)AD_ND, ad_do_d, (volatile u8 *)d, AD_DATA_PAGE, (int)fd);
    for (u32 p = 0; p < AD_NPAGES && ok; p++) {
        ok = ad_write_slice("code", ad_code, ad_cpages[p].start, ad_cpages[p].count, ad_do_c, (volatile u8 *)cmap[p], ad_cpages[p].page, (int)fd);
        ad_sync_page((const volatile u8 *)cmap[p], p);
    }
#endif
    if (ok) { puts_("DONE: every site holds the target bytes (" AD_VERB ")\n"); goto cleanup; }
    int uok = ad_undo_slice("data", ad_data, 0, (u32)AD_ND, ad_do_d, (volatile u8 *)d, AD_DATA_PAGE, (int)fd);
    for (u32 p = 0; p < AD_NPAGES; p++) {
        uok = ad_undo_slice("code", ad_code, ad_cpages[p].start, ad_cpages[p].count, ad_do_c, (volatile u8 *)cmap[p], ad_cpages[p].page, (int)fd) && uok;
        ad_sync_page((const volatile u8 *)cmap[p], p);
    }
    puts_(!uok ? "UNDO INCOMPLETE: cold boot the camera\n" : "NOT DONE: a write failed; every touched site was put back\n");
cleanup:
    if (d != -1) sys_munmap((void *)d, AD_PAGE);
    for (u32 p = 0; p < AD_NPAGES; p++) if (res[p] != -1) sys_munmap((void *)res[p], AD_ALIGN + AD_PAGE);
    sys_close((int)fd);
}
#endif

'''
    out_c = HERE / "readcheck_avdec32.c"
    out_c.write_text(rc[:i0] + multi_ad + rc[i1:], encoding="utf8")

    shas = {}
    for lvl, name in [(29, "libJit_fx3_P29_32.so"), (30, "libJit_fx3_P30_32.so")]:
        out_so = HERE / name
        cmd = [
            str(ZIGPY), "-m", "ziglang", "cc", "-target", "aarch64-linux-gnu",
            "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fPIC", "-shared",
            "-nostdlib", "-ffreestanding", "-fno-stack-protector", "-fno-builtin",
            "-fno-asynchronous-unwind-tables", "-Wl,-soname,libJit.so",
            "-Wl,--no-undefined", "-Wl,-z,now", "-g0", "-s", "-Wl,-z,max-page-size=4096",
            f"-DLEVEL={lvl}", f'-DAD_H="{hdr.name}"', "-DAVCAM_PHYS=0x401000000UL",
            f"-I{HERE}", str(out_c), "-o", str(out_so),
        ]
        subprocess.run(cmd, check=True)
        shas[name] = hashlib.sha256(out_so.read_bytes()).hexdigest()
        print(f"BUILT {name}: {out_so.stat().st_size:,} bytes, sha256={shas[name]}")
    return shas


if __name__ == "__main__":
    av = AVCAM_PATH.read_bytes()
    patched = verify_and_patch(av)
    emulate_patched(av, patched)
    generate_header_and_build(av)
