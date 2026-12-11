#!/usr/bin/env python3
"""Unicorn ARM64 end-to-end test of the compiled libJit_fx3_P29_32.so (apply) and libJit_fx3_P30_32.so (putback).
Simulates Linux ARM64 syscalls (openat, read, pread64, write, close, mmap, munmap, geteuid, getdents64)
plus MRS CTR_EL0 + DC CVAU / IC IVAU cache instructions against the real FX3 7.02 av-cam.bin!
"""
import os
import struct
from pathlib import Path
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_INTR, UC_HOOK_CODE
import unicorn.arm64_const as A

HERE = Path(__file__).resolve().parent
AVCAM_PATH = Path(os.environ.get("FX3_UNPACKED_DIR", Path(__file__).resolve().parent.parent / "unpacked/firmware.tar_unpacked/0700_part_image/dev")) / "nflasha3_unpacked/av-cam.bin"
AVCAM_PHYS = 0x401000000

def load_so_init_array(mu: Uc, so_bytes: bytes, base: int):
    # Parse ELF64 program headers + DT_INIT_ARRAY
    e_phoff = struct.unpack_from("<Q", so_bytes, 32)[0]
    e_phentsize, e_phnum = struct.unpack_from("<HH", so_bytes, 54)
    dyn_va = dyn_sz = 0
    for i in range(e_phnum):
        p_type, p_flags, p_off, p_vaddr, _, p_filesz, p_memsz, _ = struct.unpack_from("<IIQQQQQQ", so_bytes, e_phoff + i * e_phentsize)
        if p_type == 1:  # PT_LOAD
            lo = (base + p_vaddr) & ~0xFFF
            hi = (base + p_vaddr + p_memsz + 0xFFF) & ~0xFFF
            try:
                mu.mem_map(lo, hi - lo)
            except Exception:
                pass
            mu.mem_write(base + p_vaddr, so_bytes[p_off:p_off + p_filesz])
        elif p_type == 2:  # PT_DYNAMIC
            dyn_va, dyn_sz = base + p_vaddr, p_filesz
    init_arr = init_arr_sz = rela = relasz = 0
    for off in range(0, dyn_sz, 16):
        tag, val = struct.unpack("<qQ", mu.mem_read(dyn_va + off, 16))
        if tag == 0: break
        if tag == 25: init_arr = base + val
        elif tag == 27: init_arr_sz = val
        elif tag == 7: rela = base + val
        elif tag == 8: relasz = val
    # Apply R_AARCH64_RELATIVE relocations (type 1027)
    for off in range(0, relasz, 24):
        r_off, r_info, r_addend = struct.unpack("<QQq", mu.mem_read(rela + off, 24))
        assert (r_info & 0xFFFFFFFF) == 1027, f"Unexpected reloc {r_info & 0xFFFFFFFF}"
        mu.mem_write(base + r_off, struct.pack("<Q", (base + r_addend) & 0xFFFFFFFFFFFFFFFF))
    ctors = [struct.unpack("<Q", mu.mem_read(init_arr + i, 8))[0] for i in range(0, init_arr_sz, 8)]
    return ctors

def run_so(so_path: Path, av_ram: bytearray):
    mu = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    SO_BASE = 0x10000000
    STACK = 0x20000000
    MMAP_CUR = [0x30000000]
    mu.mem_map(STACK, 0x40000)
    ctors = load_so_init_array(mu, so_path.read_bytes(), SO_BASE)
    assert len(ctors) == 1

    # Track open FDs and /dev/mem mmap windows (va -> (size, phys_off))
    fds = {}
    next_fd = [10]
    out_buf = bytearray()
    mmaps = {}  # va -> (size, phys)
    ic_ops = [0]

    def read_cstr(addr):
        b = bytearray()
        while True:
            ch = mu.mem_read(addr, 1)[0]
            if ch == 0: return b.decode("utf8", "replace")
            b.append(ch); addr += 1

    def sync_mmaps_to_av():
        for va, (sz, phys) in mmaps.items():
            if phys is not None and AVCAM_PHYS <= phys < AVCAM_PHYS + len(av_ram):
                off = phys - AVCAM_PHYS
                av_ram[off:off + sz] = mu.mem_read(va, sz)

    def hook_code(uc, addr, size, _):
        insn = struct.unpack("<I", uc.mem_read(addr, 4))[0]
        # MRS Xt, CTR_EL0 = 0xD53B0020 | Rt
        if (insn & 0xFFFFFFE0) == 0xD53B0020:
            rt = insn & 31
            uc.reg_write(getattr(A, f"UC_ARM64_REG_X{rt}"), 0x84448004)  # exact FX3 CTR_EL0!
            uc.reg_write(A.UC_ARM64_REG_PC, addr + 4)
        # DC CVAU (0xD50B7B20) / IC IVAU (0xD50B7520)
        elif (insn & 0xFFFFFFE0) in (0xD50B7B20, 0xD50B7520):
            ic_ops[0] += 1
            uc.reg_write(A.UC_ARM64_REG_PC, addr + 4)

    def hook_intr(uc, intno, _):
        nr = uc.reg_read(A.UC_ARM64_REG_X8)
        x0 = uc.reg_read(A.UC_ARM64_REG_X0)
        x1 = uc.reg_read(A.UC_ARM64_REG_X1)
        x2 = uc.reg_read(A.UC_ARM64_REG_X2)
        x3 = uc.reg_read(A.UC_ARM64_REG_X3)
        x4 = uc.reg_read(A.UC_ARM64_REG_X4)
        x5 = uc.reg_read(A.UC_ARM64_REG_X5)
        ret = -38
        if nr == 175:  # geteuid
            ret = 0
        elif nr == 56:  # openat
            path = read_cstr(x1)
            fd = next_fd[0]; next_fd[0] += 1
            if path == "/tmp_wbshd/readcheck_result.txt":
                fds[fd] = ("out", 0)
                ret = fd
            elif path == "/dev/mem":
                fds[fd] = ("mem", 0)
                ret = fd
            else:
                ret = -2
        elif nr == 57:  # close
            fds.pop(x0, None)
            ret = 0
        elif nr == 64:  # write
            if fds.get(x0, (None,))[0] == "out":
                out_buf.extend(uc.mem_read(x1, x2))
                ret = x2
            else:
                ret = -9
        elif nr == 67:  # pread64
            sync_mmaps_to_av()
            if fds.get(x0, (None,))[0] == "mem" and AVCAM_PHYS <= x3 < AVCAM_PHYS + len(av_ram):
                off = x3 - AVCAM_PHYS
                uc.mem_write(x1, bytes(av_ram[off:off + x2]))
                ret = x2
            else:
                ret = -5
        elif nr == 222:  # mmap(addr, len, prot, flags, fd, off)
            size = (x1 + 0xFFF) & ~0xFFF
            fixed = bool(x3 & 0x10)
            if fixed:
                va = x0
            else:
                va = MMAP_CUR[0]
                MMAP_CUR[0] = (va + size + 0x200000) & ~0x1FFFFF
                uc.mem_map(va, size)
            if x4 != 0xFFFFFFFF and fds.get(x4, (None,))[0] == "mem":
                sync_mmaps_to_av()
                off = x5 - AVCAM_PHYS
                uc.mem_write(va, bytes(av_ram[off:off + size]))
                mmaps[va] = (size, x5)
            else:
                mmaps[va] = (size, None)
            ret = va
        elif nr == 215:  # munmap
            sync_mmaps_to_av()
            for va in [k for k in list(mmaps) if x0 <= k < x0 + x1]:
                mmaps.pop(va, None)
            ret = 0
        elif nr in (63, 61):  # read / getdents64
            ret = 0
        uc.reg_write(A.UC_ARM64_REG_X0, ret & 0xFFFFFFFFFFFFFFFF)

    mu.hook_add(UC_HOOK_CODE, hook_code)
    mu.hook_add(UC_HOOK_INTR, hook_intr)
    mu.reg_write(A.UC_ARM64_REG_SP, STACK + 0x38000)
    SENTINEL = SO_BASE + 0x4  # won't be executed because end=SENTINEL
    mu.reg_write(A.UC_ARM64_REG_LR, SENTINEL)
    mu.emu_start(ctors[0], SENTINEL)
    sync_mmaps_to_av()
    return out_buf.decode("utf8", "replace"), ic_ops[0]


av_stock = AVCAM_PATH.read_bytes()
av_ram = bytearray(av_stock)

# 1. Apply on stock FX3 7.02 av-cam.bin
out1, ic1 = run_so(HERE / "libJit_fx3_P29_32.so", av_ram)
assert "DONE: every site holds the target bytes (apply)" in out1, out1
assert ic1 >= 44, f"Expected >= 44 cache ops (22 probe + 22 post-write), got {ic1}"
diffs = [i for i in range(len(av_stock)) if av_stock[i] != av_ram[i]]
assert len(diffs) == 26, f"Expected exact 26 changed bytes across 12 words, got {len(diffs)}"
allowed = set()
for o in (0x218AB4, 0x218AC0, 0x218B30, 0x218B3C, 0x21A2C8, 0x23D878, 0x2381A0, 0x238264, 0x2385EC, 0x23BAD0, 0x1C6628, 0xBF8E70):
    allowed.update(range(o, o + 4))
assert set(diffs).issubset(allowed), f"Unexpected modified offsets: {[hex(d) for d in diffs if d not in allowed]}"
print(f"PASS  E2E 1: libJit_fx3_P29_32.so apply on stock -> DONE (icache ops={ic1}, {len(diffs)} changed bytes)")

# 2. Idempotent re-apply
out2, _ = run_so(HERE / "libJit_fx3_P29_32.so", av_ram)
assert "NOTHING TO DO: every site already holds the target bytes (apply)" in out2, out2
print("PASS  E2E 2: libJit_fx3_P29_32.so re-apply -> NOTHING TO DO (idempotent)")

# 3. Put back -> 100% byte-identical to stock av-cam.bin!
out3, ic3 = run_so(HERE / "libJit_fx3_P30_32.so", av_ram)
assert "DONE: every site holds the target bytes (put back)" in out3, out3
assert bytes(av_ram) == av_stock, "Putback did not restore exact stock av-cam.bin!"
print(f"PASS  E2E 3: libJit_fx3_P30_32.so putback -> 100% byte-identical to stock (icache ops={ic3})")

# 4. Partial-apply test: P29 already applied, now apply P29_32 -> writes ONLY the 7 new sites!
for off, new in [(0x218AB4, 0x52808F82), (0x218AC0, 0x52808F94), (0x218B30, 0x52808FC2), (0x218B3C, 0x52808FD5), (0xBF8E70, 0x10E01E0A)]:
    struct.pack_into("<I", av_ram, off, new)
out4, _ = run_so(HERE / "libJit_fx3_P29_32.so", av_ram)
assert "DONE: every site holds the target bytes (apply)" in out4 and out4.count("written and read back") == 7, out4
print("PASS  E2E 4: P29 already applied -> P29_32 cleanly adds ONLY the 7 new YC sites!")

# 5. Guard refusal test: corrupt 1 byte in page 0x1c6000 -> refuses, writes ZERO bytes!
av_bad = bytearray(av_stock)
av_bad[0x1C6010] ^= 0xFF
snap = bytes(av_bad)
out5, _ = run_so(HERE / "libJit_fx3_P29_32.so", av_bad)
assert "is not as in the file; nothing is written" in out5 and bytes(av_bad) == snap, out5
print("PASS  E2E 5: 1-byte page corruption -> REFUSED, ZERO bytes written!")
