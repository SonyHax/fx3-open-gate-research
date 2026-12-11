#!/usr/bin/env python3
"""Offline Unicorn AArch64 CPU emulation suite for the FX3 7.02 libIMDB.so + libopengate.so prototype.

Executes REAL compiled AArch64 machine code on Unicorn ARM64:
  Suite 1: Real Sony FX3 7.02 libIMDB_patched.so (IMDB_get_entries, IMDB_find_entry)
  Suite 2: Real Sony FX3 7.02 im.elf loader (0x405f5c) + resume dispatcher (0x4055f8) -> real libopengate.so
  Suite 3: Real compiled libopengate.so + real FX3 7.02 appFw.so native_mode() (0x0293019c)
           against the real unpacked FX3 7.02 cpapp-b.bin, av-cam.bin, and libmpr.so images (8 scenarios).
"""
import hashlib
import json
import os
import struct
from pathlib import Path

from elftools.elf.elffile import ELFFile
import unicorn as U
import unicorn.arm64_const as A

RESEARCH = Path(os.environ.get("FX3_RESEARCH_DIR", Path(__file__).resolve().parent.parent))
DEV = Path(os.environ.get("FX3_UNPACKED_DIR", str(RESEARCH / "unpacked/firmware.tar_unpacked/0700_part_image/dev")))
BUILD = RESEARCH / "emu/build"

CP_BASE = 0x108000
AVCAM_PHYS = 0x401000000
LIBMPR_BASE = 0x7F50000000
APPFW_BASE = 0x7F60000000
DMM_PHYS_ADDR = 0x4C0001000
DMM_MAP_VA = 0x62000000
STUB_BASE = 0x70000000
RET_SENTINEL = 0x7FFFF000
STACK_TOP = 0x68100000
STACK_SIZE = 0x100000


def align_down(x, a=0x1000):
    return x & ~(a - 1)


def align_up(x, a=0x1000):
    return (x + a - 1) & ~(a - 1)


def sha256(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()


def read_cstr(mu: U.Uc, addr: int, max_len=256) -> str:
    if not addr:
        return ""
    out = bytearray()
    for i in range(max_len):
        b = bytes(mu.mem_read(addr + i, 1))
        if b == b"\x00":
            break
        out.extend(b)
    return out.decode("utf-8", errors="replace")


def load_elf_into_uc(mu: U.Uc, path: Path, base: int, stub_map=None):
    """Load an ELF64 AArch64 executable or shared library into Unicorn, applying relocations."""
    raw = path.read_bytes()
    with open(path, "rb") as f:
        elf = ELFFile(f)
        is_pie = elf.header["e_type"] == "ET_DYN"
        bias = base if is_pie else 0

        # Map all PT_LOAD segments (merge overlapping page ranges cleanly)
        ranges = []
        for seg in elf.iter_segments():
            if seg["p_type"] != "PT_LOAD":
                continue
            lo = align_down(bias + seg["p_vaddr"])
            hi = align_up(bias + seg["p_vaddr"] + seg["p_memsz"])
            ranges.append((lo, hi))
        ranges.sort()
        merged = []
        for lo, hi in ranges:
            if merged and lo <= merged[-1][1]:
                merged[-1] = (merged[-1][0], max(merged[-1][1], hi))
            else:
                merged.append((lo, hi))
        for lo, hi in merged:
            mu.mem_map(lo, hi - lo)
            mu.mem_write(lo, b"\x00" * (hi - lo))
        for seg in elf.iter_segments():
            if seg["p_type"] != "PT_LOAD":
                continue
            va = bias + seg["p_vaddr"]
            data = seg.data()
            if data:
                mu.mem_write(va, data)

        # Collect exported symbols
        exports = {}
        dynsym = elf.get_section_by_name(".dynsym")
        sym_list = []
        if dynsym:
            for sym in dynsym.iter_symbols():
                sym_list.append(sym)
                if sym["st_shndx"] != "SHN_UNDEF" and sym.name:
                    exports[sym.name] = bias + sym["st_value"]

        # Apply .rela.dyn and .rela.plt
        for sec_name in (".rela.dyn", ".rela.plt"):
            sec = elf.get_section_by_name(sec_name)
            if not sec:
                continue
            for rel in sec.iter_relocations():
                r_type = rel["r_info_type"]
                r_off = bias + rel["r_offset"]
                r_add = rel["r_addend"]
                r_sym = rel["r_info_sym"]
                if r_type == 1027:  # R_AARCH64_RELATIVE
                    mu.mem_write(r_off, struct.pack("<Q", (bias + r_add) & 0xFFFFFFFFFFFFFFFF))
                elif r_type in (1025, 1026, 257):  # GLOB_DAT, JUMP_SLOT, ABS64
                    sname = sym_list[r_sym].name if r_sym < len(sym_list) else ""
                    if stub_map and sname in stub_map:
                        target = stub_map[sname]
                    elif sname in exports:
                        target = exports[sname] + r_add
                    else:
                        target = 0
                    mu.mem_write(r_off, struct.pack("<Q", target & 0xFFFFFFFFFFFFFFFF))
        return exports


def call_fn(mu: U.Uc, addr: int, args=(), max_insns=5_000_000) -> int:
    mu.reg_write(A.UC_ARM64_REG_SP, STACK_TOP - 0x100)
    mu.reg_write(A.UC_ARM64_REG_X30, RET_SENTINEL)
    for i, v in enumerate(args):
        mu.reg_write(getattr(A, f"UC_ARM64_REG_X{i}"), v & 0xFFFFFFFFFFFFFFFF)
    mu.emu_start(addr, RET_SENTINEL, count=max_insns)
    assert mu.reg_read(A.UC_ARM64_REG_PC) == RET_SENTINEL, f"Did not return to sentinel (PC={hex(mu.reg_read(A.UC_ARM64_REG_PC))})"
    return mu.reg_read(A.UC_ARM64_REG_X0)


def init_uc_base() -> U.Uc:
    mu = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
    # Enable FP/SIMD (CPACR_EL1) just in case compiled code uses Q registers for memcpy
    cpacr = mu.reg_read(A.UC_ARM64_REG_CPACR_EL1)
    mu.reg_write(A.UC_ARM64_REG_CPACR_EL1, cpacr | (3 << 20))
    mu.mem_map(STACK_TOP - STACK_SIZE, STACK_SIZE)
    mu.mem_map(RET_SENTINEL, 0x1000)
    mu.mem_write(RET_SENTINEL, b"\x1f\x20\x03\xd5" * 16)  # NOPs
    return mu


# ==============================================================================
# SUITE 1: Real Sony libIMDB_patched.so in Unicorn ARM64
# ==============================================================================
def run_suite_1():
    print("\n=== SUITE 1: Real FX3 7.02 libIMDB_patched.so (Unicorn ARM64) ===")
    mu = init_uc_base()
    imdb_base = 0x10000000
    exports = load_elf_into_uc(mu, BUILD / "libIMDB_patched.so", imdb_base)
    assert "IMDB_get_entries" in exports and "IMDB_find_entry" in exports

    entries_ptr = call_fn(mu, exports["IMDB_get_entries"])
    assert entries_ptr > imdb_base

    # Verify our patched hardware-proven cold+warm boot slot [51] (id 0x32f, formerly libInfraGetVersion.so)
    e51 = call_fn(mu, exports["IMDB_find_entry"], (0x32F, 0x7FFFFFFF))
    assert e51 != 0, "IMDB_find_entry(0x32f) returned NULL"
    ptrs = [struct.unpack("<Q", bytes(mu.mem_read(e51 + off, 8)))[0] for off in range(0x10, 0x48, 8)]
    strs = [read_cstr(mu, p) for p in ptrs]
    assert strs == ["libopengate.so", "GetVersion_init", "GetVersion_exit", "GetVersion_sus", "GetVersion_res", "", ""], f"Unexpected slot 51: {strs}"
    print(f"  PASS  IMDB_find_entry(0x32f) slot [51] -> {strs}")

    # Verify core Sony modules (plus libtestcmd_scn.so & libIMSample.so) remain 100% intact
    for mod_id, mask, want_so in [
        (0x83, 0xFFFFFF9F, "appFw.so"),
        (0x3C, 0xFFFFFF9F, "libmpr.so"),
        (0x16F, 0xFFFFFF9F, "libJiritsu.so"),
        (0x258, 0x7FFFFFFF, "libBizInitializer.so"),
        (0xDC, 0x7FFFFFFF, "libtestcmd_scn.so"),
        (0x7EF, 0x7FFFFFFF, "libIMSample.so"),
    ]:
        ep = call_fn(mu, exports["IMDB_find_entry"], (mod_id, mask))
        assert ep != 0
        so_ptr = struct.unpack("<Q", bytes(mu.mem_read(ep + 0x10, 8)))[0]
        got_so = read_cstr(mu, so_ptr)
        assert got_so == want_so, f"Expected {want_so}, got {got_so}"
    print("  PASS  All core Sony IMDB entries + libtestcmd_scn.so + libIMSample.so untouched")
    return 2


# ==============================================================================
# SUITE 2: Real Sony im.elf loader (0x405f5c) + resume dispatcher (0x4055f8)
# ==============================================================================
def run_suite_2():
    print("\n=== SUITE 2: Real FX3 7.02 im.elf loader -> libIMDB_patched.so -> libopengate.so passthrough (Unicorn ARM64) ===")
    mu = init_uc_base()

    # Create stub table for im.elf & libopengate passthrough/worker
    mu.mem_map(STUB_BASE, 0x2000)
    mu.mem_write(STUB_BASE, b"\xc0\x03\x5f\xd6" * (0x2000 // 4))  # RET everywhere
    stub_addrs = {
        "dlopen": STUB_BASE + 0x00,
        "dlsym": STUB_BASE + 0x10,
        "dlerror": STUB_BASE + 0x20,
        "dlclose": STUB_BASE + 0x30,
        "open": STUB_BASE + 0x40,
        "pthread_create": STUB_BASE + 0x50,
        "pthread_detach": STUB_BASE + 0x60,
        "usleep": STUB_BASE + 0x70,
        "orig_gv_init": STUB_BASE + 0x80,
        "orig_gv_res": STUB_BASE + 0x90,
        "orig_gv_sus": STUB_BASE + 0xA0,
        "orig_gv_exit": STUB_BASE + 0xB0,
    }

    imdb_exports = load_elf_into_uc(mu, BUILD / "libIMDB_patched.so", 0x10000000)
    og_exports = load_elf_into_uc(mu, BUILD / "libopengate.so", 0x20000000, stub_map=stub_addrs)
    load_elf_into_uc(mu, DEV / "nflasha15_unpacked/bin/im.elf", 0x0, stub_map=stub_addrs)

    events = []
    spawned_workers = []
    FAKE_OG_HANDLE = 0xCAFE0001
    FAKE_GV_HANDLE = 0xCAFE0002

    def hook_code(mu, addr, size, _):
        if addr == stub_addrs["dlopen"]:
            name = read_cstr(mu, mu.reg_read(A.UC_ARM64_REG_X0))
            events.append(("dlopen", name))
            if name == "libopengate.so":
                mu.reg_write(A.UC_ARM64_REG_X0, FAKE_OG_HANDLE)
            elif name == "/usr/lib/libInfraGetVersion.so":
                mu.reg_write(A.UC_ARM64_REG_X0, FAKE_GV_HANDLE)
            else:
                mu.reg_write(A.UC_ARM64_REG_X0, 0)
        elif addr == stub_addrs["dlsym"]:
            h = mu.reg_read(A.UC_ARM64_REG_X0)
            sym = read_cstr(mu, mu.reg_read(A.UC_ARM64_REG_X1))
            events.append(("dlsym", hex(h), sym))
            if h == FAKE_OG_HANDLE:
                mu.reg_write(A.UC_ARM64_REG_X0, og_exports.get(sym, 0))
            elif h == FAKE_GV_HANDLE:
                m = {
                    "GetVersion_init": stub_addrs["orig_gv_init"],
                    "GetVersion_res": stub_addrs["orig_gv_res"],
                    "GetVersion_sus": stub_addrs["orig_gv_sus"],
                    "GetVersion_exit": stub_addrs["orig_gv_exit"],
                }
                mu.reg_write(A.UC_ARM64_REG_X0, m.get(sym, 0))
            else:
                mu.reg_write(A.UC_ARM64_REG_X0, 0)
        elif addr in (stub_addrs["orig_gv_init"], stub_addrs["orig_gv_res"], stub_addrs["orig_gv_sus"], stub_addrs["orig_gv_exit"]):
            tag = {
                stub_addrs["orig_gv_init"]: "orig_GetVersion_init",
                stub_addrs["orig_gv_res"]: "orig_GetVersion_res",
                stub_addrs["orig_gv_sus"]: "orig_GetVersion_sus",
                stub_addrs["orig_gv_exit"]: "orig_GetVersion_exit",
            }[addr]
            events.append(("forwarded", tag))
            mu.reg_write(A.UC_ARM64_REG_X0, 0)
        elif addr == stub_addrs["pthread_create"]:
            tid_ptr = mu.reg_read(A.UC_ARM64_REG_X0)
            fn_va = mu.reg_read(A.UC_ARM64_REG_X2)
            arg_va = mu.reg_read(A.UC_ARM64_REG_X3)
            mu.mem_write(tid_ptr, struct.pack("<Q", 0xBEEF0001))
            spawned_workers.append((fn_va, arg_va))
            events.append(("pthread_create", hex(fn_va)))
            mu.reg_write(A.UC_ARM64_REG_X0, 0)
        elif addr == stub_addrs["pthread_detach"]:
            events.append(("pthread_detach", hex(mu.reg_read(A.UC_ARM64_REG_X0))))
            mu.reg_write(A.UC_ARM64_REG_X0, 0)
        elif addr in (stub_addrs["dlerror"], stub_addrs["dlclose"], stub_addrs["usleep"]):
            mu.reg_write(A.UC_ARM64_REG_X0, 0)
        elif addr == stub_addrs["open"]:
            path = read_cstr(mu, mu.reg_read(A.UC_ARM64_REG_X0))
            events.append(("open", path))
            mu.reg_write(A.UC_ARM64_REG_X0, (-1) & 0xFFFFFFFFFFFFFFFF)

    mu.hook_add(U.UC_HOOK_CODE, hook_code, begin=STUB_BASE, end=STUB_BASE + 0x100)

    # Fetch live-proven cold+warm boot slot [51] (id 0x32f) via IMDB_find_entry
    e51 = call_fn(mu, imdb_exports["IMDB_find_entry"], (0x32F, 0x7FFFFFFF))
    out_handle_va = STACK_TOP - 0x40
    mu.mem_write(out_handle_va, b"\x00" * 8)

    # Execute Sony's real im.elf loader FUN_00405f5c(e51, &handle) -> GetVersion_init()!
    rc_load = call_fn(mu, 0x405F5C, (e51, out_handle_va))
    got_handle = struct.unpack("<Q", bytes(mu.mem_read(out_handle_va, 8)))[0]
    assert rc_load == 0 and got_handle == FAKE_OG_HANDLE, f"im.elf loader failed: rc={rc_load}, h={hex(got_handle)}"
    assert ("dlopen", "libopengate.so") in events
    assert ("dlsym", hex(FAKE_OG_HANDLE), "GetVersion_init") in events
    assert ("dlopen", "/usr/lib/libInfraGetVersion.so") in events
    assert ("forwarded", "orig_GetVersion_init") in events
    assert len(spawned_workers) == 2  # 1x C1 watcher thread + 1x boot worker
    # Boot worker is the second spawned thread (index 1); run it to clear g_worker_active
    wfn, warg = spawned_workers.pop()
    call_fn(mu, wfn, (warg,))
    assert ("open", "/setting/open_gate.dat") in events
    print("  PASS  im.elf 0x405f5c loaded slot [51] -> forwarded GetVersion_init() + started C1 watcher + boot worker")

    # Execute Sony's real im.elf warm-boot resume dispatcher FUN_004055f8(handle, "GetVersion_res", 1)!
    res_str_va = STACK_TOP - 0x80
    mu.mem_write(res_str_va, b"GetVersion_res\x00")
    events.clear()
    spawned_workers.clear()
    rc_res = call_fn(mu, 0x4055F8, (FAKE_OG_HANDLE, res_str_va, 1))
    assert rc_res == 0
    assert ("dlsym", hex(FAKE_OG_HANDLE), "GetVersion_res") in events
    assert ("forwarded", "orig_GetVersion_res") in events
    assert len(spawned_workers) == 1  # C1 watcher is already running; only 1 boot worker spawned!
    wfn, warg = spawned_workers.pop()
    call_fn(mu, wfn, (warg,))
    assert ("open", "/setting/open_gate.dat") in events
    print("  PASS  im.elf 0x4055f8 dispatched GetVersion_res() -> forwarded stock + warm-boot worker (no dup watcher)")
    return 2


# ==============================================================================
# SUITE 3: Full FX3 7.02 Virtual Camera Model + Real libopengate.so + Real appFw native_mode
# ==============================================================================
class VirtualFX3:
    def __init__(self, manifest, cp_stock, av_stock, lm_stock, appfw_raw):
        self.manifest = manifest
        self.cp_stock = cp_stock
        self.av_stock = av_stock
        self.lm_stock = lm_stock
        self.appfw_raw = appfw_raw
        self.vfs = {}  # virtual /setting files
        self.reset_ram()

    def reset_ram(self):
        """Simulate power-off / cold boot: reset all volatile camera RAM to Sony 7.02 stock (keep /setting)."""
        self.cp = bytearray(self.cp_stock)
        self.cp_ram = {}  # RAM-only coprocessor regions (outsize + stored_record)
        for addr_s, hex_b in self.manifest["outsz_guards"]:
            a = int(addr_s, 16)
            for i, b in enumerate(bytes.fromhex(hex_b)):
                self.cp_ram[a + i] = b
        for addr_s, old_h, _ in self.manifest["outsz_sites"]:
            a = int(addr_s, 16)
            for i, b in enumerate(bytes.fromhex(old_h)):
                self.cp_ram[a + i] = b
        sr_a = int(self.manifest["stored_rec_addr"], 16)
        for i, b in enumerate(bytes.fromhex(self.manifest["stored_rec_stock_hex"])):
            self.cp_ram[sr_a + i] = b

        self.av = bytearray(self.av_stock)
        self.lm = bytearray(self.lm_stock)

    def cp_read_line(self, line_addr: int) -> bytes:
        assert (line_addr & 63) == 0, f"Unaligned CP DMA read: {hex(line_addr)}"
        off = line_addr - CP_BASE
        if 0 <= off and off + 64 <= len(self.cp):
            return bytes(self.cp[off:off + 64])
        return bytes(self.cp_ram.get(line_addr + i, 0) for i in range(64))

    def cp_write_line(self, line_addr: int, data: bytes):
        assert (line_addr & 63) == 0 and len(data) == 64
        off = line_addr - CP_BASE
        if 0 <= off and off + 64 <= len(self.cp):
            self.cp[off:off + 64] = data
        else:
            for i, b in enumerate(data):
                self.cp_ram[line_addr + i] = b


def run_suite_3():
    print("\n=== SUITE 3: Real libopengate.so + Real appFw.so native_mode() (0x0293019c) vs Real FX3 7.02 Firmware Images ===")
    manifest = json.loads((BUILD / "fx3_sites_manifest.json").read_text())
    cp_stock = (DEV / "nflasha8_unpacked/cpapp-b.bin").read_bytes()
    av_stock = (DEV / "nflasha3_unpacked/av-cam.bin").read_bytes()
    lm_stock = (DEV / "nflasha15_unpacked/lib/libmpr.so").read_bytes()
    appfw_raw = (DEV / "nflasha15_unpacked/lib/appFw.so").read_bytes()

    cp_stock_sha = sha256(cp_stock)
    av_stock_sha = sha256(av_stock)
    lm_stock_sha = sha256(lm_stock)

    cam = VirtualFX3(manifest, cp_stock, av_stock, lm_stock, appfw_raw)
    mu = init_uc_base()

    # Map real FX3 7.02 appFw.so native_mode() (0x0293019c) + its global state page (0x08226000 -> 0x08226d90)!
    nm_page_off = align_down(0x0293019C)
    mu.mem_map(APPFW_BASE + nm_page_off, 0x1000)
    mu.mem_write(APPFW_BASE + nm_page_off, appfw_raw[nm_page_off:nm_page_off + 0x1000])
    # Notice appFw.so native_mode() computes ADRP relative to PC:
    # (APPFW_BASE + 0x02930000) + (0x0821c000 - 0x02930000) + 0x538 + 0xa858 = APPFW_BASE + 0x08226d90!
    sysmode_va = APPFW_BASE + 0x08226D90
    mu.mem_map(align_down(sysmode_va), 0x1000)

    def set_sysmode(mode_val: int):
        mu.mem_write(sysmode_va, struct.pack("<I", mode_val))

    # Map DMM buffer window
    mu.mem_map(DMM_MAP_VA, 0x2000)

    # Stub addresses
    mu.mem_map(STUB_BASE, 0x2000)
    mu.mem_write(STUB_BASE, b"\xc0\x03\x5f\xd6" * (0x2000 // 4))
    stubs = {
        "dlsym": STUB_BASE + 0x00,
        "open": STUB_BASE + 0x10,
        "close": STUB_BASE + 0x20,
        "read": STUB_BASE + 0x30,
        "pread": STUB_BASE + 0x40,
        "pwrite": STUB_BASE + 0x50,
        "fsync": STUB_BASE + 0x60,
        "rename": STUB_BASE + 0x70,
        "mmap": STUB_BASE + 0x80,
        "munmap": STUB_BASE + 0x90,
        "_Z9dmm_allocjPj": STUB_BASE + 0xA0,
        "_Z8dmm_freej": STUB_BASE + 0xB0,
        "sen_dma_transfer": STUB_BASE + 0xC0,
        "dlopen": STUB_BASE + 0xD0,
        "pthread_create": STUB_BASE + 0xE0,
        "pthread_detach": STUB_BASE + 0xF0,
        "usleep": STUB_BASE + 0x100,
        "_ZN10InfraInput11GetInstanceEv": STUB_BASE + 0x110,
        "_ZN10InfraInput20GetPhyKeyStatusCacheEiP21_InfraInputPhyKeyData": STUB_BASE + 0x120,
        "_ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE": STUB_BASE + 0x130,
        "_ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi": STUB_BASE + 0x140,
        "_ZN14CIFInfraIndctr11GetInstanceEv": STUB_BASE + 0x150,
        "_ZN14CIFInfraIndctr15ReleaseInstanceEv": STUB_BASE + 0x160,
        "_ZN14CIFInfraIndctr8SetStateEiRN11InfraIndctr6TStateE": STUB_BASE + 0x170,
    }

    og_exports = load_elf_into_uc(mu, BUILD / "libopengate.so", 0x20000000, stub_map=stubs)

    # Runtime OS emulation state (including VIPT code-page mmaps + CTR_EL0 + I-cache ops)
    VIPT_POOL_BASE = 0x50000000
    state = {
        "fds": {},
        "next_fd": 10,
        "dmm_allocs": 0,
        "dmm_frees": 0,
        "mmaps": 0,
        "munmaps": 0,
        "dma_reads": 0,
        "dma_writes": 0,
        "av_writes": 0,
        "av_code_writes": 0,
        "lm_writes": 0,
        "ic_ops": 0,
        "vipt_next": VIPT_POOL_BASE,
        "vipt_res": {},      # res_va -> size
        "vipt_pages": {},    # mapped_page_va -> (res_va, av_file_off)
        "av_maps": {},       # mapped_va -> (size, av_file_off, len)
        "fail_dma_write_at": None,  # 1-based write count to fail
        "c1_pressed": 0,
        "c1_cb_fn": 0,
        "c1_cb_registered_key": 0,
        "tally_events": [],
    }
    INPUT_EV_BUF = STUB_BASE + 0x1800

    proc_maps_text = (
        "".join(f"{0x7000000000 + i*0x10000:012x}-{0x7000001000 + i*0x10000:012x} r-xp 00000000 b3:0f {i} /usr/lib/libpad_{i:03d}.so\n" for i in range(90))
        + f"{LIBMPR_BASE:012x}-{LIBMPR_BASE + len(lm_stock):012x} r-xp 00000000 b3:0f 100 /usr/lib/libmpr.so\n"
        f"{APPFW_BASE:012x}-{APPFW_BASE + 0x3d10000:012x} r-xp 00000000 b3:0f 101 /usr/lib/appFw.so\n"
    ).encode("ascii")

    def ret_val(v):
        mu.reg_write(A.UC_ARM64_REG_X0, v & 0xFFFFFFFFFFFFFFFF)

    def sync_vipt_to_av():
        for pva, (_, av_off) in state["vipt_pages"].items():
            cam.av[av_off:av_off + 4096] = mu.mem_read(pva, 4096)

    def hook_og_sysinsns(mu, addr, size, _):
        insn = struct.unpack("<I", bytes(mu.mem_read(addr, 4)))[0]
        # MRS Xt, CTR_EL0 = 0xD53B0020 | Rt
        if (insn & 0xFFFFFFE0) == 0xD53B0020:
            rt = insn & 31
            mu.reg_write(getattr(A, f"UC_ARM64_REG_X{rt}"), 0x84448004)  # real FX3 CTR_EL0 (VIPT)!
            mu.reg_write(A.UC_ARM64_REG_PC, addr + 4)
        # DC CVAU (0xD50B7B20) / IC IVAU (0xD50B7520)
        elif (insn & 0xFFFFFFE0) in (0xD50B7B20, 0xD50B7520):
            sync_vipt_to_av()
            state["ic_ops"] += 1
            mu.reg_write(A.UC_ARM64_REG_PC, addr + 4)

    mu.hook_add(U.UC_HOOK_CODE, hook_og_sysinsns, begin=0x20000000, end=0x20020000)

    def hook_code(mu, addr, size, _):
        x0 = mu.reg_read(A.UC_ARM64_REG_X0)
        x1 = mu.reg_read(A.UC_ARM64_REG_X1)
        x2 = mu.reg_read(A.UC_ARM64_REG_X2)
        x3 = mu.reg_read(A.UC_ARM64_REG_X3)
        x4 = mu.reg_read(A.UC_ARM64_REG_X4)
        x5 = mu.reg_read(A.UC_ARM64_REG_X5)

        if addr == stubs["dlsym"]:
            sym = read_cstr(mu, x1)
            ret_val(stubs.get(sym, 0))
        elif addr == stubs["usleep"]:
            ret_val(0)
        elif addr == stubs["_ZN10InfraInput11GetInstanceEv"]:
            ret_val(0xCAFE1000)
        elif addr == stubs["_ZN10InfraInput20GetPhyKeyStatusCacheEiP21_InfraInputPhyKeyData"]:
            # Simulate real FX3 hardware: tactile C1 returns 0x7fffffff in cache -> callback path MUST drive state!
            ret_val(0x7FFFFFFF)
        elif addr == stubs["_ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE"]:
            assert x0 == 0xCAFE1000 and x1 != 0 and x2 != 0
            mu.mem_write(x1, struct.pack("<I", 7))
            state["c1_cb_fn"] = x2
            ret_val(1)
        elif addr == stubs["_ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi"]:
            assert x0 == 0xCAFE1000 and (x1 & 0xFFFFFFFF) == 7 and (x3 & 0xFFFFFFFF) == 1
            kcode, ev_id, sub_c = struct.unpack("<III", bytes(mu.mem_read(x2, 12)))
            assert kcode == 0xA7 and ev_id == 1 and sub_c == 0x7FFFFFFE
            state["c1_cb_registered_key"] = kcode
            ret_val(1)
        elif addr == stubs["_ZN14CIFInfraIndctr11GetInstanceEv"]:
            ret_val(0xCAFE2000)
        elif addr == stubs["_ZN14CIFInfraIndctr15ReleaseInstanceEv"]:
            ret_val(0)
        elif addr == stubs["_ZN14CIFInfraIndctr8SetStateEiRN11InfraIndctr6TStateE"]:
            assert x0 == 0xCAFE2000
            led_id = x1 & 0xFFFFFFFF
            on_val, ptn, kind = struct.unpack("<iii", bytes(mu.mem_read(x2, 12)))
            assert led_id in (0x6A, 0x83, 0x67, 0xD2), f"Unexpected LED id: {hex(led_id)}"
            assert ptn == -1 and kind == -1
            if led_id == 0x6A:  # record once per 4-LED pulse
                state["tally_events"].append(on_val)
            ret_val(0)
        elif addr == stubs["_Z9dmm_allocjPj"]:
            assert x0 == 0x1000
            state["dmm_allocs"] += 1
            mu.mem_write(x1, struct.pack("<I", 0x42))
            ret_val(DMM_PHYS_ADDR)
        elif addr == stubs["_Z8dmm_freej"]:
            assert (x0 & 0xFFFFFFFF) == 0x42
            state["dmm_frees"] += 1
            ret_val(0)
        elif addr == stubs["sen_dma_transfer"]:
            direction, src, dst, n = x0 & 0xFFFFFFFF, x1, x2, x3 & 0xFFFFFFFF
            assert n == 64, f"Expected 64B DMA line, got {n}"
            if direction == 0:
                assert dst == DMM_PHYS_ADDR
                state["dma_reads"] += 1
                mu.mem_write(DMM_MAP_VA, cam.cp_read_line(src))
                ret_val(0)
            else:
                assert src == DMM_PHYS_ADDR
                state["dma_writes"] += 1
                if state["fail_dma_write_at"] is not None and state["dma_writes"] == state["fail_dma_write_at"]:
                    state["fail_dma_write_at"] = None  # trigger once, allow rollback!
                    ret_val(1)
                    return
                cam.cp_write_line(dst, bytes(mu.mem_read(DMM_MAP_VA, 64)))
                ret_val(0)
        elif addr == stubs["open"]:
            path = read_cstr(mu, x0)
            flags = x1 & 0xFFFFFFFF
            fd = state["next_fd"]
            if path == "/proc/self/maps":
                state["fds"][fd] = {"kind": "maps", "pos": 0}
            elif path == "/dev/mem":
                state["fds"][fd] = {"kind": "devmem", "sync": bool(flags & 0x101000)}
            elif path == "/proc/self/mem":
                state["fds"][fd] = {"kind": "selfmem"}
            elif path.startswith(("/setting/", "/image_msa/", "/image_msb/", "/mnt/sd0/", "/mnt/sd1/")):
                if (flags & 3) == 0:  # O_RDONLY
                    if path not in cam.vfs:
                        ret_val(-1)
                        return
                    state["fds"][fd] = {"kind": "vfs", "path": path, "pos": 0}
                else:
                    if flags & 0x200:
                        cam.vfs[path] = bytearray()
                    elif path not in cam.vfs:
                        cam.vfs[path] = bytearray()
                    state["fds"][fd] = {"kind": "vfs", "path": path, "pos": 0}
            else:
                ret_val(-1)
                return
            state["next_fd"] += 1
            ret_val(fd)
        elif addr == stubs["close"]:
            fd = x0 & 0xFFFFFFFF
            assert fd in state["fds"], f"Double/bad close fd={fd}"
            del state["fds"][fd]
            ret_val(0)
        elif addr == stubs["read"]:
            fd = x0 & 0xFFFFFFFF
            ent = state["fds"][fd]
            if ent["kind"] == "maps":
                chunk = proc_maps_text[ent["pos"]:ent["pos"] + x2]
                ent["pos"] += len(chunk)
                mu.mem_write(x1, chunk)
                ret_val(len(chunk))
            elif ent["kind"] == "vfs":
                data = bytes(cam.vfs[ent["path"]])
                chunk = data[ent["pos"]:ent["pos"] + x2]
                ent["pos"] += len(chunk)
                mu.mem_write(x1, chunk)
                ret_val(len(chunk))
            else:
                ret_val(-1)
        elif addr == stubs["pread"]:
            sync_vipt_to_av()
            fd = x0 & 0xFFFFFFFF
            ent = state["fds"][fd]
            if ent["kind"] == "devmem":
                off = x3 - AVCAM_PHYS
                assert 0 <= off and off + x2 <= len(cam.av)
                mu.mem_write(x1, bytes(cam.av[off:off + x2]))
                ret_val(x2)
            elif ent["kind"] == "selfmem":
                off = x3 - LIBMPR_BASE
                assert 0 <= off and off + x2 <= len(cam.lm)
                mu.mem_write(x1, bytes(cam.lm[off:off + x2]))
                ret_val(x2)
            else:
                ret_val(-1)
        elif addr == stubs["pwrite"]:
            fd = x0 & 0xFFFFFFFF
            ent = state["fds"][fd]
            data = bytes(mu.mem_read(x1, x2))
            if ent["kind"] == "devmem":
                off = x3 - AVCAM_PHYS
                assert 0 <= off and off + x2 <= len(cam.av)
                cam.av[off:off + x2] = data
                state["av_writes"] += 1
                ret_val(x2)
            elif ent["kind"] == "selfmem":
                off = x3 - LIBMPR_BASE
                assert 0 <= off and off + x2 <= len(cam.lm)
                cam.lm[off:off + x2] = data
                state["lm_writes"] += 1
                ret_val(x2)
            elif ent["kind"] == "vfs":
                buf = cam.vfs[ent["path"]]
                end = x3 + len(data)
                if len(buf) < end:
                    buf.extend(b"\x00" * (end - len(buf)))
                buf[x3:end] = data
                ret_val(len(data))
            else:
                ret_val(-1)
        elif addr == stubs["fsync"]:
            ret_val(0)
        elif addr == stubs["rename"]:
            oldp = read_cstr(mu, x0)
            newp = read_cstr(mu, x1)
            cam.vfs[newp] = cam.vfs.pop(oldp)
            ret_val(0)
        elif addr == stubs["mmap"]:
            length = x1
            flags = x3 & 0xFFFFFFFF
            if flags & 0x20:  # MAP_ANONYMOUS (VIPT reservation)
                va = state["vipt_next"]
                size = (length + 0xFFF) & ~0xFFF
                mu.mem_map(va, size)
                state["vipt_res"][va] = size
                state["vipt_next"] = (va + size + 0x200000) & ~0x1FFFFF
                state["mmaps"] += 1
                ret_val(va)
            elif flags & 0x10:  # MAP_FIXED (VIPT code page inside reservation)
                va = x0
                av_off = x5 - AVCAM_PHYS
                assert 0 <= av_off and av_off + 4096 <= len(cam.av)
                # Verify exact VIPT color alignment matches FX3 kernel VA!
                assert ((va ^ (0xFFFFFFC001000000 + av_off)) & 0x1FFFFF) == 0, "VIPT color mismatch!"
                mu.mem_write(va, bytes(cam.av[av_off:av_off + 4096]))
                parent = next(r for r, sz in state["vipt_res"].items() if r <= va < r + sz)
                state["vipt_pages"][va] = (parent, av_off)
                state["av_code_writes"] += 1
                ret_val(va)
            elif x5 == (DMM_PHYS_ADDR & ~0xFFF):
                state["mmaps"] += 1
                ret_val(DMM_MAP_VA)
            else:
                av_off = x5 - AVCAM_PHYS
                assert 0 <= av_off and av_off + x1 <= len(cam.av), f"Unexpected mmap off={hex(x5)} len={hex(x1)}"
                va = state["vipt_next"]
                sz = (x1 + 0xFFF) & ~0xFFF
                state["vipt_next"] += max(sz, 0x10000)
                mu.mem_map(va, sz, U.UC_PROT_READ | U.UC_PROT_WRITE)
                mu.mem_write(va, bytes(cam.av[av_off:av_off + x1]))
                state["av_maps"][va] = (sz, av_off, x1)
                state["mmaps"] += 1
                ret_val(va)
        elif addr == stubs["munmap"]:
            if x0 == DMM_MAP_VA:
                state["munmaps"] += 1
                ret_val(0)
            elif x0 in state["vipt_res"]:
                sync_vipt_to_av()
                sz = state["vipt_res"].pop(x0)
                for pva in [k for k, (par, _) in list(state["vipt_pages"].items()) if par == x0]:
                    state["vipt_pages"].pop(pva, None)
                mu.mem_unmap(x0, sz)
                state["munmaps"] += 1
                ret_val(0)
            elif x0 in state["av_maps"]:
                sz, av_off, mlen = state["av_maps"].pop(x0)
                cam.av[av_off:av_off + mlen] = mu.mem_read(x0, mlen)
                mu.mem_unmap(x0, sz)
                if not state["av_maps"] and not state["vipt_res"]:
                    state["vipt_next"] = VIPT_POOL_BASE
                state["munmaps"] += 1
                ret_val(0)
            else:
                raise AssertionError(f"Unexpected munmap({hex(x0)}, {hex(x1)})")

    mu.hook_add(U.UC_HOOK_CODE, hook_code, begin=STUB_BASE, end=STUB_BASE + 0x200)

    def check_no_leaks():
        assert len(state["fds"]) == 0, f"FD leak: {state['fds']}"
        assert state["dmm_allocs"] == state["dmm_frees"], f"DMM leak: {state['dmm_allocs']} vs {state['dmm_frees']}"
        assert state["mmaps"] == state["munmaps"], f"mmap leak: {state['mmaps']} vs {state['munmaps']}"
        assert len(state["vipt_res"]) == 0 and len(state["vipt_pages"]) == 0

    def s32(v):
        return v - 0x100000000 if v >= 0x80000000 else v

    def verify_mode_sites(mode_val: int):
        """mode_val: 0=OFF, 1=OPEN_GATE_4K (REC+PB), 2=PLAYBACK_ONLY (PB only, REC stock)."""
        touched_cp = set()
        touched_av = set()
        touched_lm = set()
        for s in manifest["sites"]:
            dom, grp, addr = s["dom"], s["grp"], s["addr"]
            want_on = (mode_val == 1) or (mode_val == 2 and grp == 2)
            want = bytes.fromhex(s["new"] if want_on else s["old"])
            if dom == 0:
                off = addr - CP_BASE
                if 0 <= off and off + len(want) <= len(cam.cp):
                    got = bytes(cam.cp[off:off + len(want)])
                    if want_on:
                        for k in range(len(want)): touched_cp.add(off + k)
                else:
                    got = bytes(cam.cp_ram[addr + k] for k in range(len(want)))
            elif dom == 1:
                got = bytes(cam.cp_ram[addr + k] for k in range(len(want)))
            elif dom in (2, 4):
                got = bytes(cam.av[addr:addr + len(want)])
                if want_on:
                    for k in range(len(want)): touched_av.add(addr + k)
            elif dom == 3:
                got = bytes(cam.lm[addr:addr + len(want)])
                if want_on:
                    for k in range(len(want)): touched_lm.add(addr + k)
            assert got == want, f"Mismatch mode={mode_val} dom={dom} addr={hex(addr)}: got {got.hex()}, want {want.hex()}"

        if mode_val == 0:
            assert sha256(bytes(cam.cp)) == cp_stock_sha
            assert sha256(bytes(cam.av)) == av_stock_sha
            assert sha256(bytes(cam.lm)) == lm_stock_sha
        else:
            for i in range(len(cp_stock)):
                if i not in touched_cp:
                    assert cam.cp[i] == cp_stock[i], f"Unexpected CP byte change at {hex(CP_BASE + i)}"
            for i in range(len(av_stock)):
                if i not in touched_av:
                    assert cam.av[i] == av_stock[i], f"Unexpected av-cam byte change at {hex(i)}"
            for i in range(len(lm_stock)):
                if i not in touched_lm:
                    assert cam.lm[i] == lm_stock[i], f"Unexpected libmpr byte change at {hex(i)}"

    def verify_patched_avcam_playback_exec():
        """Execute the mutated cam.av machine code in a fresh Unicorn instance to prove avdec32_fx3_v1 works live!"""
        m2 = U.Uc(U.UC_ARCH_ARM64, U.UC_MODE_ARM)
        BASE = 0x40000000
        m2.mem_map(BASE, (len(cam.av) + 0xFFF) & ~0xFFF)
        m2.mem_write(BASE, bytes(cam.av))
        m2.mem_map(0x70000000, 0x100000)
        # 1. yc_unit_type(3840x2560) -> 0x369 (15 bufs)
        m2.reg_write(A.UC_ARM64_REG_X0, 0x70000000)
        m2.reg_write(A.UC_ARM64_REG_W1, 3840)
        m2.reg_write(A.UC_ARM64_REG_W2, 2560)
        m2.emu_start(BASE + 0x2385C0, BASE + 0x238610)
        assert m2.reg_read(A.UC_ARM64_REG_W0) == 0x369
        assert struct.unpack("<I", bytes(m2.mem_read(0x70056F44, 4)))[0] == 15
        # 2. vdt_flow_pcie_read_image(3840x2560) -> 0x488 (7 units)
        m2.mem_write(0x70000000 + 822, struct.pack("<HH", 3840, 2560))
        m2.reg_write(A.UC_ARM64_REG_X19, 0x70000000)
        m2.reg_write(A.UC_ARM64_REG_X25, 0x70001000)
        m2.emu_start(BASE + 0x1C6610, BASE + 0x1C6648)
        assert struct.unpack("<I", bytes(m2.mem_read(0x70001000 + 84, 4)))[0] == 0x488
        # 3. 10-bit OutputFormat -> 13 (5/4 EBC) & ycCompress -> 5 & row0 -> 7690x4320
        m2.mem_write(0x70000010, struct.pack("<Q", 0x70000400))
        m2.mem_write(0x70000400 + 72, struct.pack("<I", 1))
        m2.mem_write(0x70000400 + 92, struct.pack("<HH", 3840, 2560))
        m2.reg_write(A.UC_ARM64_REG_X21, 0x70000000)
        m2.reg_write(A.UC_ARM64_REG_X22, 0x70000200)
        m2.reg_write(A.UC_ARM64_REG_X23, 0x70000400)
        m2.emu_start(BASE + 0x21A244, BASE + 0x21A2D0)
        assert m2.mem_read(0x70000200 + 41, 1)[0] == 13
        m2.mem_write(0x70000200 + 40, bytes([6]))
        m2.reg_write(A.UC_ARM64_REG_X0, 0x70000400)
        m2.reg_write(A.UC_ARM64_REG_X25, 0x70000200)
        m2.emu_start(BASE + 0x23D86C, BASE + 0x23D8DC)
        assert m2.mem_read(0x70000200 + 40, 1)[0] == 5
        assert struct.unpack_from("<HH", cam.av, 0xBF8E70) == (7690, 4320)

    passed = 0

    # Case 1: Fresh stock boot (no open_gate.dat, no SD override)
    set_sysmode(2)  # Stills
    rc = s32(call_fn(mu, og_exports["og_init"]))
    assert rc == 0 and call_fn(mu, og_exports["og_selected"]) == 0
    assert state["dma_writes"] == 0 and state["av_writes"] == 0 and state["av_code_writes"] == 0 and state["lm_writes"] == 0
    verify_mode_sites(0)
    check_no_leaks()
    print("  PASS [1/11] Fresh boot (no open_gate.dat): stays OFF, 0 writes, stock SHA-256 intact")
    passed += 1

    # Case 2: Movie-mode guard via REAL FX3 appFw.so native_mode() (0x0293019c)
    set_sysmode(3)  # Movie!
    rc = s32(call_fn(mu, og_exports["og_select"], (1,)))
    assert rc == -2, f"Expected OG_ERR_IN_MOVIE (-2), got {rc}"
    assert state["dma_writes"] == 0 and state["av_writes"] == 0 and state["av_code_writes"] == 0 and state["lm_writes"] == 0
    assert "/setting/open_gate.dat" not in cam.vfs
    check_no_leaks()
    print("  PASS [2/11] Real appFw.so native_mode()=3 (Movie): refused with OG_ERR_IN_MOVIE (-2), 0 writes")
    passed += 1

    # Case 3: Apply OPEN_GATE_4K in Stills — ALL 6 designs (L5+L16+L19v2+S16+I19+AVDEC32)
    set_sysmode(2)
    rc = s32(call_fn(mu, og_exports["og_select"], (1,)))
    assert rc == 0, f"og_select(1) failed: {rc}"
    assert call_fn(mu, og_exports["og_selected"]) == 1
    assert state["av_code_writes"] == 11 and state["ic_ops"] == 22  # 11 DC CVAU + 11 IC IVAU
    assert "/setting/open_gate.dat" in cam.vfs and len(cam.vfs["/setting/open_gate.dat"]) == 16
    verify_mode_sites(1)
    check_no_leaks()
    print(f"  PASS [3/11] og_select(OPEN_GATE_4K): all 598 sites applied (av_code=11, ic_ops={state['ic_ops']}), 0 stray bytes")
    passed += 1

    # Case 4: Execute real patched FX3 av-cam.bin playback machine code on cam.av
    verify_patched_avcam_playback_exec()
    print("  PASS [4/11] Patched av-cam.bin machine code verified live: yc=0x369, rdimg=0x488, fmt=13, comp=5, row0=7690x4320")
    passed += 1

    # Case 5: Idempotent og_resume() while already applied -> 0 redundant writes
    w_before = (state["dma_writes"], state["av_writes"], state["av_code_writes"], state["lm_writes"])
    rc = s32(call_fn(mu, og_exports["og_resume"]))
    assert rc == 0
    assert (state["dma_writes"], state["av_writes"], state["av_code_writes"], state["lm_writes"]) == w_before
    check_no_leaks()
    print("  PASS [5/11] og_resume() when already applied: 0 redundant writes (strictly idempotent)")
    passed += 1

    # Case 6: Simulated power-off / cold boot -> RAM wiped to stock, /setting/open_gate.dat survives -> og_init() restores all 598 sites!
    cam.reset_ram()
    verify_mode_sites(0)
    rc = s32(call_fn(mu, og_exports["og_init"]))
    assert rc == 0 and call_fn(mu, og_exports["og_selected"]) == 1
    verify_mode_sites(1)
    check_no_leaks()
    print("  PASS [6/11] Simulated cold boot: og_init() auto-restored all 598 sites (rec + 3:2 playback) from /setting/open_gate.dat")
    passed += 1

    # Case 7: SD-card OPENGATE.OFF emergency override -> beats persisted OPEN_GATE_4K and restores 100% stock!
    cam.vfs["/image_msa/OPENGATE.OFF"] = bytearray()
    rc = s32(call_fn(mu, og_exports["og_init"]))
    assert rc == 0 and call_fn(mu, og_exports["og_selected"]) == 0
    verify_mode_sites(0)
    check_no_leaks()
    del cam.vfs["/image_msa/OPENGATE.OFF"]
    print("  PASS [7/11] SD-card /image_msa/OPENGATE.OFF override: forced 100% stock SHA-256 over persisted ON")
    passed += 1

    # Case 8: SD-card OPENGATE.PB override -> PLAYBACK_ONLY (100% stock 60p/120p/S&Q recording + active 3:2 playback!)
    cam.vfs["/image_msa/OPENGATE.PB"] = bytearray()
    rc = s32(call_fn(mu, og_exports["og_init"]))
    assert rc == 0 and call_fn(mu, og_exports["og_selected"]) == 2
    verify_mode_sites(2)
    verify_patched_avcam_playback_exec()
    check_no_leaks()
    del cam.vfs["/image_msa/OPENGATE.PB"]
    print("  PASS [8/11] SD-card /image_msa/OPENGATE.PB: PLAYBACK_ONLY (recording 100% stock for 60p/120p/S&Q + 3:2 playback ON)")
    passed += 1

    # Case 9: Toggle OFF -> byte-for-byte SHA-256 restore of cpapp-b.bin, av-cam.bin (code + data), libmpr.so
    rc = s32(call_fn(mu, og_exports["og_select"], (0,)))
    assert rc == 0 and call_fn(mu, og_exports["og_selected"]) == 0
    verify_mode_sites(0)
    check_no_leaks()
    print("  PASS [9/11] og_select(OFF): all 3 Sony firmware images (incl. 6 av-cam code pages) restored SHA-256 byte-for-byte stock")
    passed += 1

    # Case 10: Foreign byte guard (corrupt 1 byte in libmpr.so MP4 header site -> must abort with 0 writes)
    cam.lm[0x21FF3C] ^= 0x01
    w_before = (state["dma_writes"], state["av_writes"], state["av_code_writes"], state["lm_writes"])
    rc = s32(call_fn(mu, og_exports["og_select"], (1,)))
    assert rc == -8, f"Expected OG_ERR_FOREIGN (-8), got {rc}"
    assert (state["dma_writes"], state["av_writes"], state["av_code_writes"], state["lm_writes"]) == w_before
    cam.lm[0x21FF3C] ^= 0x01
    check_no_leaks()
    print("  PASS [10/11] Foreign byte detection: aborted with OG_ERR_FOREIGN (-8) and 0 writes")
    passed += 1

    # Case 11: Mid-apply DMA failure -> automatic transactional rollback to exact stock SHA-256!
    state["fail_dma_write_at"] = state["dma_writes"] + 25
    rc = s32(call_fn(mu, og_exports["og_select"], (1,)))
    assert rc == -9, f"Expected OG_ERR_IO (-9), got {rc}"
    verify_mode_sites(0)
    check_no_leaks()
    print("  PASS [11/15] Mid-apply DMA fault at write #25: automatic rollback restored exact Sony stock SHA-256 (0 leaks)")
    passed += 1

    # Case 12: C1 short tap (1.0 s = 10 ticks) in Photo mode via real InfraInput::SetCallback -> must NOT toggle!
    def set_c1_event(down: int):
        if state["c1_cb_fn"] == 0:
            assert s32(call_fn(mu, og_exports["og_c1_poll_step"])) == 0
            assert state["c1_cb_fn"] != 0 and state["c1_cb_registered_key"] == 0xA7
        mu.mem_write(INPUT_EV_BUF, struct.pack("<III", 1, 0, down))
        call_fn(mu, state["c1_cb_fn"], (7, INPUT_EV_BUF))

    set_sysmode(4)  # Photo mode (real FX3 *sysmode=4)
    state["tally_events"].clear()
    set_c1_event(1)
    for _ in range(10):
        assert s32(call_fn(mu, og_exports["og_c1_poll_step"])) == 0
    set_c1_event(0)
    assert s32(call_fn(mu, og_exports["og_c1_poll_step"])) == 0
    assert call_fn(mu, og_exports["og_selected"]) == 0 and len(state["tally_events"]) == 0
    print("  PASS [12/15] C1 short tap (1.0s) via InfraInput::SetCallback in Photo mode: ignored (0 toggles, 0 blinks)")
    passed += 1

    # Case 13: C1 long hold (2.0 s = 20 ticks) in Movie mode (*sysmode=3) -> must NOT toggle!
    set_sysmode(3)  # Movie mode
    set_c1_event(1)
    for _ in range(20):
        assert s32(call_fn(mu, og_exports["og_c1_poll_step"])) == 0
    set_c1_event(0)
    assert s32(call_fn(mu, og_exports["og_c1_poll_step"])) == 0
    assert call_fn(mu, og_exports["og_selected"]) == 0 and len(state["tally_events"]) == 0
    print("  PASS [13/15] C1 long hold (2.0s) in Movie mode: ignored (C1 keeps normal Movie function)")
    passed += 1

    # Case 14: C1 hold 1.5 s (15 ticks) in Photo mode -> toggles OFF -> OPEN_GATE_4K, persists, 3x CIFInfraIndctr blinks, debounced!
    set_sysmode(4)
    state["tally_events"].clear()
    set_c1_event(1)
    res = [s32(call_fn(mu, og_exports["og_c1_poll_step"])) for _ in range(15)]
    assert res[:14] == [0] * 14 and res[14] == 1, f"Unexpected C1 toggle result: {res}"
    for _ in range(10):
        assert s32(call_fn(mu, og_exports["og_c1_poll_step"])) == 0
    assert call_fn(mu, og_exports["og_selected"]) == 1
    assert state["tally_events"] == [1, 0, 1, 0, 1, 0], f"Expected 3x tally blinks, got {state['tally_events']}"
    verify_mode_sites(1)
    check_no_leaks()
    print("  PASS [14/15] C1 hold 1.5s in Photo mode -> OPEN_GATE_4K (all 598 sites ON, 3x CIFInfraIndctr blink, debounced)")
    passed += 1

    # Case 15: Release C1, then hold 1.5 s in Photo mode -> toggles OPEN_GATE_4K -> PLAYBACK_ONLY (stock 16:9 rec + 3:2 playback), 1x long blink!
    set_c1_event(0)
    assert s32(call_fn(mu, og_exports["og_c1_poll_step"])) == 0
    state["tally_events"].clear()
    set_c1_event(1)
    res = [s32(call_fn(mu, og_exports["og_c1_poll_step"])) for _ in range(15)]
    assert res[:14] == [0] * 14 and res[14] == 2, f"Unexpected C1 toggle-back result: {res}"
    assert call_fn(mu, og_exports["og_selected"]) == 2
    assert state["tally_events"] == [1, 0], f"Expected 1x long tally blink, got {state['tally_events']}"
    verify_mode_sites(2)
    verify_patched_avcam_playback_exec()
    check_no_leaks()
    print("  PASS [15/15] C1 hold 1.5s again in Photo mode -> PLAYBACK_ONLY (100% stock 16:9 rec + 3:2 playback, 1x long tally blink)")
    passed += 1

    return passed


def main():
    p1 = run_suite_1()
    p2 = run_suite_2()
    p3 = run_suite_3()
    total = p1 + p2 + p3
    print(f"\nALL {total}/{total} UNICORN AARCH64 EMULATION CHECKS PASSED.")


if __name__ == "__main__":
    main()
