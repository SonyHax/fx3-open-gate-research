# Sony ILME-FX3 (Ver. 7.02) — Offline Firmware Architecture Map

Read-only structural analysis of Sony's official ILME-FX3 Ver. 7.02 `BODYDATA.DAT` (SHA-256 `f040affe234a8b6ec996ba616108c0014573f3cf28deb8b442fd0be091cac854`, 811,876,768 bytes), unpacked with `DavidBuchanan314/fwtool.py` (`a7iv` branch) to assess porting a persistent in-camera open-gate module (modeled on `leogenot/sony-a7m4-custom-firmware-open-gate` + `ArcaneLantern/fx3-open-gate-test`).

No files on any camera were touched; no flashable package or updater bypass was generated.

---

## 1. Package Identity (`unpacked/config.yaml`)

- **Model ID:** `0x91030080` (`ILME-FX3`)
- **Version:** `7.02` (Region `0`)
- **Encryption:** `CXD90057_k8` (BIONZ XR SoC family, shared with ILCE-7M4 / ILCE-7SM3)
- **USB PIDs:** Normal `054C:{0448, 047D, 0D15, 0D16, 0D19, 0D1A, 0DA0, 0DA1, 0F4B}`, Updater `054C:03E2`

---

## 2. eMMC Partition Layout (`0300_partconf/partinf.conf` & `0700_part_image/dev`)

| Partition | Size (conf) | Image in 7.02 | FS / Format | Mountpoint | Role |
| --- | ---: | ---: | --- | --- | --- |
| `/dev/nflasha1` | 23.94 MiB | *(not in `0700_part_image`)* | FAT + initrd | — | On-camera Updater (`SYSTEM (Updater)`) |
| `/dev/nflasha2` | 20 MiB | — | vfat (rw) | `/setting` | Persistent settings (`DmmCfg.bin`, ideal home for `/setting/open_gate.dat`) |
| `/dev/nflasha3` | 75 MiB | 30 MiB | FAT12 | `/system` | `vmlinux.bin` (6.6 MB), `initrd.img` (5.2 MB), `av-cam.bin` (13.35 MB) |
| `/dev/nflasha4` | 12 MiB | — | raw | — | MPR Flash Backup |
| `/dev/nflasha5` | 300 MiB | 199 MiB | `WBI2` | — | Warm Boot Image (hibernation snapshot) |
| `/dev/nflasha6` | 25 MiB | — | — | — | Jiritsu service partition |
| `/dev/nflasha7` | 16 MiB | 5.0 MiB | ext2 (ro, 0.32 MB free) | `/rootfs` | `sbin/init`, `sbin/init2`, `sbin/initrc/*` |
| `/dev/nflasha8` | 64 MiB | 21 MiB | FAT12 | `/cp` | `cpapp-b.bin` (15.98 MB), `DmmCfg.bin` (43.3 KB), `cpImg.dat`, `loader_spi.bin` |
| `/dev/nflasha10` | 12 MiB | — | vfat (rw) | `/tmp`, `/etc`, `/var` | Work partition |
| `/dev/nflasha11` | 500 MiB | — | vfat (rw) | `/log` | Logs |
| `/dev/nflasha12` | 40 MiB | — | vfat (rw) | `/cert` | Network / certs |
| `/dev/nflasha15` | 500 MiB | 458 MiB | ext2 (ro, **23.99 MB free**) | `/usr` | `lib/appFw.so`, `lib/libsencore.so`, `lib/libmpr.so`, `lib/libJiritsu.so`, `bin/bootin.elf`, `share/app/string_*.uxc` |

`0701_part_image_sum/part_image.sum` records per-partition CRC32 + byte sizes for `nflasha3`, `nflasha5`, `nflasha7`, `nflasha8`, and `nflasha15`.

---

## 3. Cross-Check Against `ArcaneLantern/fx3-open-gate-test`

All pinned FX3 7.02 targets in `fx3_expected.json` match the unpacked firmware byte-for-byte:

| Artifact | Path in 7.02 | SHA-256 (prefix) | Status |
| --- | --- | --- | --- |
| `libmpr.so` | `nflasha15/lib/libmpr.so` | `9aeef3b9edb3d011…` | **MATCH** |
| `libsencore.so` | `nflasha15/lib/libsencore.so` | `a2907111c4a22314…` | **MATCH** |
| `libJiritsu.so` | `nflasha15/lib/libJiritsu.so` | `bdef58b24a3b67b4…` | **MATCH** |
| `cpapp-b.bin` (4 ID pages) | `nflasha8/cpapp-b.bin` (load base `0x108000`) | `0x128000`, `0x4a8000`, `0x857000`, `0xaeb000` | **4/4 MATCH** |
| `DmmCfg.bin` raw buffer | `nflasha8/DmmCfg.bin` @ `0x7f8c` | `0x1a93000` / `0x1a92d00` (~27.86 MB) | **Verified** (no `DmmCfg.bin` edit needed!) |

---

## 4. Runtime & `appFw.so` Structure (Compared to A7 IV Blueprint)

### Boot & Launch Chain
1. `nflasha7/sbin/init` mounts `/proc`, runs `insmod_drv1` (`dma330.ko`, `crypt-emmc.ko`, `emmc.ko`), aliases `/dev/cnflasha*` → `/dev/nflasha*`, pivots to `/rootfs`, and execs `/sbin/init2`.
2. `sbin/init2` mounts `/setting`, `/system`, `/cp`, `/usr` (`nflasha15` ext2 ro), runs `insmod_drv2` (`dmm.ko DmmConfig=/setting/DmmCfg.bin`, `pciedma.ko`, `usbg_sen.ko`, `codec_drv.ko`, etc.), and launches `/usr/bin/bootin.elf &`.
3. `libIMDB.so` loads `appFw.so` into the camera application process alongside `libsencore.so` and `libmpr.so`.

### Key Symbols for In-Camera RAM Patching (`libsencore.so`)
The exact three symbols used by A7 IV's in-camera open-gate module (`og_mem.c`, via `dlsym(0, ...)`) exist in FX3 7.02's `libsencore.so`:
- `_Z9dmm_allocjPj` @ `0xecd0`
- `_Z8dmm_freej` @ `0xeed4`
- `sen_dma_transfer` @ `0x13c24`

### `appFw.so` ELF64 AArch64 Layout
- **File size:** `79,015,712` bytes (`0x4b5af20`)
- **`dlsym` PLT / GOT:** PLT VA `0x1592cc0`, GOT `0x47cc9f0` (FX3 equivalent of A7 IV's `0x17166a0`)
- **Program headers:** 6 entries at `e_phoff = 0x40`
  - `PH[0]` `LOAD R-X`: file `0x00000000..0x03d0f79d` (`.text` `0x01594680..0x02f88bc8`, `.rodata` `0x02f88be0..0x03d0957a`)
  - `PH[1]` `LOAD RW-`: file `0x03d10000..0x04b5a730`, VA `0x03d20000..0x09dc5778` (`.data` + `.bss` `0x0525b048`)
  - `PH[2]` `DYNAMIC`, `PH[3]` `GNU_EH_FRAME`, `PH[4]` `GNU_STACK`, `PH[5]` `GNU_RELRO`
- **No pre-existing 50 KB code cave:** Only a 2,147-byte (`0x863`) zero alignment gap exists between `PH[0]` and `PH[1]`. (A7 IV's `sony-a7m4-custom-firmware-open-gate` used a 50 KB gap only because Erlla's base CFW had already relocated `e_phoff` to EOF and appended extra `PT_LOAD` segments.)
- **Notable FX3 `appFw.so` symbols/strings:** `N5model28sequence_set_de_squeeze_dispE`, `extern_BKID_APP_EXTERN_DE_SQUEEZE_DISP`, `set_param_anamo_desqueeze_scale_msg`, `FACTOR_DCI4K_24_00P_FOR_MOVIE_RECMODE`, `No30_FileFormat` / `No46_FileFormat`, `No43_CineEIBaseISO`, `GetMediaInfo`.
- **Menu string banks (`uxc\x07`, UTF-8):** `102` files in `nflasha15/share/app/string_*.uxc` (34 languages × 3 layout variants: base, `_f`, `_g`). Entries prefix UTF-8 text with a 32-bit little-endian tag `0x1e_XX_YYYY`; `appFw.so` references the same string by swapping the top byte `0x1e` → **`0x02`** (`0x02_XX_YYYY`).
- **Single exported `.dynsym`:** `Application_System_Init` @ `0x016efb90` (264 B); loaded by `libIMDB.so` (`BIZ_Init`, `BIZ_Suspend`, `BIZ_Resume`).

### Shooting-Screen Presenter Registration Hooks (FX3 7.02 `appFw.so`)
Located via `.rela.dyn` pointers into the 2,480 `No<N>_*` widget-name pool (`0x031034f9..0x0311efc3`, 88-byte widget records) traced back through `.got` `ADRP+LDR` loads. All three are identical compiler-generated presenter registration functions with indirect `BLR x2` at `+0x50` (direct FX3 counterparts to A7 IV's `0x1ddab68` / `0x1e56b2c` hooks):

| Presenter | Widget Table VA | Widgets | GOT Slot | Function Entry | `BLR x2` Hook VA |
| --- | --- | ---: | --- | --- | --- |
| Presenter A (`No1008_Background..No1429_ConditionGroupicon`) | `0x044af468` | 290 | `0x047a3e58` | `0x01e6ae48` | `0x01e6ae98` |
| Presenter B (`No506_MarkerDisplay..No746_DuringimagewriteforSlot`) | `0x044216a0` | 226 | `0x0473eb60` | `0x01e7a554` | `0x01e7a5a4` |
| Presenter C (`No74_FocusMap..No34_tp_gauge...`) | `0x044ac4f8` | 99 | `0x04764cb0` | `0x01e6d900` | `0x01e6d950` |

### System Mode Getter (`native_mode` Equivalent, Still vs Movie)
- **Function VA:** `0x0293019c` (5 instructions: `ADRP x0, 0x0821c000; MOV x1, #0xa858; ADD x0, x0, #0x538; ADD x0, x0, x1; RET`)
- **Returned address:** `0x08226d90` (`global_state 0x0821c538 + 0xa858`), `const volatile uint32_t *`
- **Verified call profile:** 447 total callers across `appFw.so`; direct `LDR wR, [x0]; CMP wR, #imm` checks match Sony's confirmed system-mode enum: **`3` = Movie** (41 hits), **`2` = Stills** (26 hits), **`4` = Playback** (24 hits), `5` (24 hits), `1` (8 hits).
- **Additional verified UI/layout anchors:** `process_input_event` (`0x030fa123`), `presenter_controller_manager` (`0x030d5f3a`), `EVENT_INPUT_KEY_TACT_CUSTOM3_ON` (`0x03c352ae`), `vdf_set_yuv_layout` (`0x0391668f`).

### Menu Groups, Item & Option Tables (FX3 7.02 `appFw.so`)
- **Menu group table (`0x03d20000..0x03d40000`, 60 groups, stride `0x1f0` = 496 B):** 16-byte header `{u32 gid, u32 title_sid, u32 count, u32 0}` followed by **20 slots** of `{u64 mid, u64 leaf_ptr, u64 page_ptr}`:
  - **`Shooting > Media`** (`gid=1`, `title=0x02006252`) @ **`0x03d279b8`** (`4/20` used; remaining **16 slots / 384 B all zero**):
    - `[0]` `mid=138` (`Format`, `leaf=0x0431aa08`)
    - `[1]` `mid=139` *(Rec. Media Settings, `page=0x043b1ac0`)*
    - `[2]` `mid=143` (`Recover Image DB`, `leaf=0x0434a950`)
    - `[3]` `mid=144` (`Display Media Info.`, `leaf=0x043641c0`)
  - **`Shooting > Shutter/Silent`** (`gid=14`, `title=0x02006295`) @ **`0x03d292f8`** (`17/20` used): `mid=310` (`Shutter Mode`), `mid=311` (`Shutter Speed`), `mid=312` (`Angle`), `mid=316` (`Auto Slow Shutter`).
  - **`Setup > Display Option`** (`gid=53`, `title=0x0200628c`) @ **`0x03d30f38`** (`12/20` used; 8 zero slots free): `mid=799..810`, including `mid=803` (`Display LUT`, `leaf=0x0431dc80`) and `mid=804` (`De-Squeeze Display`, `leaf=0x0433ada0`).
- **Flat `mid` → item pointer lookup table:** Base **`0x0480be08`** (`slot = 0x0480be08 + mid * 8`), verified for `mid=310` (`0x0480c7b8`), `mid=803` (`0x0480d720`), `mid=804` (`0x0480d728`), `mid=805` (`0x0480d730`).
- **Menu item descriptor records:** Stride **`0xa0`** bytes (`+0x00` title string ID, `+0x0c` help string ID, `+0x34` option count, `+0x38` option array pointer, `+0x50`/`+0x58` callback pointers):
  - **Shutter Mode** (`mid=310 / 0x136`): record @ `0x0432a000`, title `0x021c7c7c`, 2 options @ `0x0432ccb8`, callbacks `0x01e34b14` / `0x01e1baa8`.
  - **De-Squeeze Display** (`mid=804 / 0x324`): record @ `0x0433ada0`, title `0x021c7aba`, 5 options @ `0x0433f740`, callbacks `0x01e34b14` / `0x01e01210`.
- **Menu option descriptor records:** Stride **`0x98`** bytes per option. Verified De-Squeeze Display options @ `0x0433f740`:
  - `opt[0]` (`0x0433f740`): id `0x954` → `"Off"` (`0x021c63aa`)
  - `opt[1]` (`0x0433f7d8`): id `0x955` → `"1.3x"` (`0x021c6253`)
  - `opt[2]` (`0x0433f870`): id `0x956` → `"2.0x"` (`0x021c674c`)
  - `opt[3]` (`0x0433f908`): id `0x957` → `"1.5x"` (`0x021c7d0a`)
  - `opt[4]` (`0x0433f9a0`): id `0x958` → `"1.6x"` (`0x021c7d09`)

### Warm Boot Image (`nflasha5`, `WBI2`, 209 MB) — Mechanism Solved
Direct scan of `nflasha5` confirmed uncompressed RAM pages captured **after** `appFw.so`, `libsencore.so`, and `libmpr.so` are already loaded (`BIZ_Init`, `BIZ_Suspend`, `BIZ_Resume`, `Application_System_Init`, `/usr/lib/appFw.so` `link_map`, and `appFw.so` `.dynstr` appear inside `nflasha5`).
- **How CXD90057 CFW handles it (verified in `Erlla/sony-a7m4-custom-firmware` `a7m4/firmware.py`):** Changing `nflasha5`'s 4-byte magic from **`WBI2` → `WBI3`** cleanly invalidates the Warm Boot snapshot so `vmlinux.bin` skips hibernation restore and cold-boots straight from `nflasha15/lib/appFw.so`—ensuring any extended `PT_LOAD` segments or `DT_NEEDED` libraries load cleanly every boot without stale VMA/link_map mismatches.

---

## 5. Summary: Offline Map Complete — What Remains Before Hardware

Every offline architectural anchor needed to design an A7 IV-style in-camera open-gate module for FX3 7.02 is now mapped:
- **RAM-patch primitives (`libsencore.so`):** `_Z9dmm_allocjPj` (`0xecd0`), `_Z8dmm_freej` (`0xeed4`), `sen_dma_transfer` (`0x13c24`), plus `appFw.so` `dlsym` PLT (`0x1592cc0`) and verified `DmmCfg.bin` raw buffer (27.86 MB, no edit needed).
- **Lifecycle & mode hooks (`appFw.so`):** Shooting-screen presenter registration `BLR x2` hooks (`0x01e6ae98`, `0x01e7a5a4`, `0x01e6d950`) and system-mode getter `0x0293019c` (`*ptr == 3` Movie, `2` Stills, `4` Playback).
- **Menu insertion & persistence:** `Shooting > Media` (`0x03d279b8`, 16 free slots) or `Setup > Display Option` (`0x03d30f38`, 8 free slots), flat `mid` table (`0x0480be08`), `uxc\x07` string banks (`0x1e` → `0x02`), `/setting` rw vfat (`nflasha2`), and `nflasha5` `WBI2` → `WBI3` cold-boot switch.

**Real-hardware prerequisites before any persistent flash work:**
1. **Run Arcane Lantern's RAM-only kit (`a3049e6`) on your physical FX3 7.02 first** — **DONE (2026-11-26):** Confirmed working end-to-end on physical ILME-FX3 7.02 from macOS arm64 (XAVC HS 4K 24p + XAVC S-I 4K 24p All-Intra 228.8 Mbps, native 3:2 in DaVinci Resolve with `L19 v2` headers, 3:2 rear LCD).
2. **Hardware recovery net first:** Nobody has publicly verified David Buchanan's CXD90057 Sony 15-pin Multi-port UART + RP2040-Zero recovery payload on an FX3 yet. Do **not** flash `nflasha1` or `nflasha15` until full eMMC backup & recovery is confirmed on FX3 hardware.

---

## 6. REA Native Dissection — Best Permanent Integration Points (FX3 7.02)

Dissected with REA (Ghidra 12.1.4 headless + `objdump`) across `libIMDB.so`, `im.elf`, `libsencore.so`, `libOnDemandLoader.so`, `libmpr.so`, and `appFw.so`.

### Observed Binary Evidence
- **`libIMDB.so` (70 KB, `ev_e5089b42e424e26d10a44ee1d67ddbe99d307d51333fdedf8b569190153e1570`):** Sony's Initialization Module DataBase. `IMDB_get_entries()` returns a static table at `0x11ce38` of **224** `0x48`-byte module descriptors (`IMDB_find_entry`, `IMDB_find_target_bit`), listing every shared library loaded into the camera process alongside its `init`, `exit`, `suspend`, `resume`, `inact`, and `act` symbol names—including `[81] libmpr.so`, `[141] libBizInitializer.so` (`BIZ_Init`, `BIZ_Suspend`, `BIZ_Resume`), `[143] appFw.so` (`Application_System_Init`), and unused sample/stress entries `[221]..[223]` (`libIMStress.so`, `libIMStress2.so`, `libIMSample.so`).
- **`im.elf` (40 KB, `ev_eec6f263fb32da5e0a5047b72f89adfdb7f8417103ce57e27f6283d1cbadf5ee`):** Single-process shared-library host. Functions `0x405e24` / `0x405f5c` iterate `libIMDB.so` entries, `dlopen` each `.so` into `im.elf`, and call its `init` symbol (`+0x18`); `0x4055f8` dispatches `suspend`/`resume` callbacks via `dlsym`. Thus `appFw.so`, `libsencore.so`, and `libmpr.so` all share one address space inside `im.elf`.
- **`libsencore.so` (368 KB, `ev_5ec09e07fbf13a3886d4fba9bf4aded4cf416fab0caade88e0f937f084006017`):**
  - `dmm_alloc(size, &id)` (`0x10ecd0`) / `dmm_free(id)` (`0x10eed4`) allocate/release contiguous DMM physical buffers via OSAL message queue `0x61003c`.
  - `sen_dma_transfer(dir, src, dst, size)` (`0x113c24`) calls `sen_control_cache_cp()` and executes `ioctl(open("/dev/pcidma", O_RDWR), 0x40185001, &req)` for cache-coherent coprocessor RAM transfers.
- **`appFw.so` presenter & menu callbacks (`objdump`):**
  - `0x01e6ae48` and `0x01e7a554` are **per-widget loops** (indirect `BLR x2` runs per widget), **not** one-shot presenter constructors—hooking inside those loops without an idempotency guard would fire hundreds of times per screen draw.
  - `0x01e01210` (De-Squeeze Display `+0x58` callback) is confirmed to be the **menu-item getter** (`lock(0x2aa1ea8)` → `val = *get_field(0x293a300)` → `unlock(0x2aa1ab4)` → `return w0`).
- **`libmpr.so` MP4 header sites (`objdump`):** `0x21ff3c` and `0x220074` are hardcoded `mov w6, #0x870` (2160) / `mov w7, #0xf00` (3840) immediates inside the MP4 header writer (patched in RAM by `L19 v2` to `mov w6, #0xa00` = 2560).

### Architectural Comparison — Where to Make Open Gate Permanent

| Strategy | Touched Partitions | Pros | Cons / Risks |
| --- | --- | --- | --- |
| **1. `libIMDB.so` Native Plugin (`/usr/lib/libopengate.so`) + Menu Hook** *(Best FX3 architecture)* | `nflasha15` (new `/usr/lib/libopengate.so` + 1 entry in 70 KB `libIMDB.so` + menu pointers in `appFw.so`) + `nflasha5` (`WBI2`→`WBI3`) | **Zero 75 MB `appFw.so` ELF PHDR relocation.** Standard AArch64 `.so` loaded cleanly by Sony's own `im.elf` with native `init` + `resume` lifecycle hooks and direct `libsencore.so` linking. Keeps `cpapp-b.bin`, `av-cam.bin`, `libmpr.so` 100% stock on disk; menu toggle cleanly restores 16:9 / 60p / 120p. | Still requires verified FX3 Fastboot recovery before flashing `nflasha15` + `nflasha5`, plus mapping exact `appFw.so` menu setter/commit/disabled hooks (or running headless from `/setting/open_gate.dat` initially). |
| **2. `appFw.so` Appended `PT_LOAD` Module (A7 IV `leogenot` model)** | `nflasha15` (`appFw.so` PHDR relocation + string banks) + `nflasha5` (`WBI2`→`WBI3`) | Proven on A7 IV (`beta-0.2`); single-file `appFw.so` self-contained. | Harder on stock FX3 than A7 IV because stock FX3 `appFw.so` has no pre-existing 50 KB code cave; requires relocating `e_phoff` to EOF on a 75 MB binary. |
| **3. Static Binary Patch (`cpapp-b.bin` + `av-cam.bin` + `libmpr.so`)** | `nflasha8`, `nflasha3`, `nflasha15` | No runtime reconciler needed; works even without `WBI2` change. | **Not recommended:** Permanently breaks 4K 60p/120p (crashes on 60p) and locks rear LCD to 3:2 with no menu Off switch; touches 3 partitions including `/cp` and `/system`. |

### Live FX3 Dump Cross-Check (2026-11-26, `CT6_20261126T154750Z_fx3_dump`)
Cross-referencing the live FX3 7.02 `/proc/self/status`, `/proc/self/maps`, and `/sys/module/liro/parameters/*` against `libIMDB.so` and REA Ghidra (`ev_65303b5a864ad74ae4add442a6caf1019d7539207317c14ebf7321f3b6432221`):
- **Single-process proof:** `im.elf` (`Pid 531`, `Uid 0`) maps `appFw.so` (`7f4388f000`), `libmpr.so` (`7f525d5000`), `libJiritsu.so` (`7f714c4000`), `libsencore.so` (`7f7471d000`), and `libIMDB.so` (`7f7bb8a000`) in the same address space (121 unique `.so`s loaded).
- **Slot `[223]` (`libIMSample.so`) is NOT loaded on normal boot**, whereas **slot `[161]` (`libtestcmd_scn.so`, 10 KB, `h0=0x20000002`, `prio=0xff`) IS always loaded right after `appFw.so` (`[143]`)**.
- **REA decompilation of `libtestcmd_scn.so` (`ev_65303b5a…`):** Pure factory-test scenario runner (`testcmd_scn_init` @ `0x1010cc` spawns one idle thread blocking on OSAL queue `0xdc0292`, `dlopen`ing `/usr/scenario/<name>.so:scenario_run()` only on factory test messages). That makes slot `[161]` (`libtestcmd_scn.so`) a **hardware-proven active boot hook** that runs after `appFw.so`, `libsencore.so`, and `libmpr.so` are all loaded—no guessing `libIMDB.so` priority masks!
- **`appFw.so` live executable tail:** `7f4388f000–7f4759f000 r-xp` confirms the 2,147-byte zero tail (`0x03d0f79d..0x03d10000`) is mapped executable in RAM (usable for safe, volatile RAM-only hooks like A7S III's `lcdcycle_s3` without touching flash).
- **`liro` parameters:** `/sys/module/liro/parameters/adr = 17196646400` (`0x401000000`) confirms `liro` is the `av-cam.bin` loader/resume module (`load=0`, `liro_resume_async=0`).

### `P29` (`avdec8k_fx3_v1`) Physical Test & Playback Bottleneck Trace (2026-11-29)
- **Physical test (`CT6_20261129T163933Z_fx3_P29`):** First hardware run of `P29` on FX3 7.02 (`CTR_EL0 0x84448004`, VIPT I-cache, 4× Cortex-A35 `0xd04` rev 2). All 4 code sites (`0x218ab4`, `0x218ac0`, `0x218b30`, `0x218b3c`) + data site (`0xbf8e70`) applied and verified cleanly (`OUTCOME: DONE`).
- **Observed behavior:** 16:9 playback works normally; **both** 3:2 XAVC HS 4K (HEVC 4:2:0) and 3:2 XAVC S-I 4K (H.264 4:2:2) broke past `"Unable to display"`, displayed the **full 3:2 frame** for a couple of frames, then stopped with `"Movie error. Cannot play back."` Camera remained completely responsive afterward.
- **Root-cause trace in `av-cam.bin` + `DmmCfg.bin`:**
  - `dec/imola_dec_state.cpp` (`0x238180`, `0x23824c`, `0x2385c0`, `0x23bab8`) picks decoded YC output buffer DMM ID by `width * height`: `<= 2048×1080` → `0x36a` (20 bufs), `<= 4096×2160` (`8,847,360`) → `0x369` (15 bufs; FX3 `DmmCfg.bin` has **4** Main + **8** Coproc = 12 units × `13,271,040 B`), **`> 4096×2160` (`3840×2560 = 9,830,400`) → `0x498`** (`max_bufs = 8`, `key 0x5f2`).
  - FX3 7.02 `DmmCfg.bin` only defines **`1` unit** (`30,824,400 B` in `0x663`, which is `53,084,160 B` total) of `0x498` on Main + **`2` units** (`53,084,160 B`) on Coproc = **`3` units total**.
  - Same `> 4096×2160` threshold in `vdt_flow_pcie_read_image.cpp` (`0x1c6610..0x1c6644`) switches from `0x488` (`7` units × `13.27 MB` across `0x662`+`0x7fa`) to **`0x489`** (`key 0x5e2`, **only `2` units** × `30.82 MB`).
- **Hardware-Verified Fix (`avdec32_fx3_v1`, `CT6_20261129T172923Z_fx3_avdec32_apply`):**
  - Added 7 ARM64 instruction patches across 5 `av-cam.bin` code pages on top of `P29` (`playback_fix/build_and_emu.py`, 6/6 Unicorn + 5/5 ELF E2E PASS):
    - `0x21a2c8`: `0x321f0be8` → `0x528001a8` (`OutputFormat` 14→13, 10-bit EBC `5/4` = `12,288,000 B` for `3840×2560`; 8-bit `10` untouched)
    - `0x23d878`: `0xaa1703e0` → `0x14000017` (`PLAY_PROPERTY_NOTIFY` `b 0x23d8d4`, 10-bit `ycCompress = 5`; 8-bit `6` untouched)
    - `0x2381a0`, `0x238264`, `0x2385ec`, `0x23bad0`: `add w*, w*, #1620, lsl #12` → `#1920, lsl #12` (`8,847,361` → `10,076,161`, keeps `3840×2560` in `0x369` 12 units × `13.27 MB`)
    - `0x1c6628`: `add w9, w10, #1620, lsl #12` → `#1920, lsl #12` (`vdt_flow_pcie_read_image` keeps `3840×2560` in `0x488` 7 units × `13.27 MB`)
  - **Result on physical ILME-FX3 7.02:** Both **3840×2560 XAVC HS 4K (10-bit HEVC)** and **3840×2560 XAVC S-I 4K (10-bit All-Intra 4:2:2)** play back in-camera in full 3:2! Ordinary 16:9 clips also play normally. (Independent of open-gate recording steps `L5`/`L16`/`L19`/`S16`/`I19`, which have zero site overlap.)
- **Permanent-Plugin Prototype v2 (`emu/libopengate.c` → `emu/build/libopengate.so` 46 KB + `emu/build/libIMDB_patched.so` slot `[161]`):**
  - Switched `libIMDB_patched.so` from unused slot `[223]` to hardware-proven active boot slot `[161]` (`libtestcmd_scn.so` → `libopengate.so`, `mod_id=0xdc`).
  - Integrated all 598 sites (38 guards): `L5 + L16 + L19v2 + S16 + I19` + `avdec32_fx3_v1` (11 `av-cam.bin` code words via VIPT color-aligned `mmap` + `dc cvau`/`ic ivau` + `0xbf8e70`).
  - Added 3 modes (`OFF=0`, `OPEN_GATE_4K=1`, `PLAYBACK_ONLY=2` for stock 60p/120p/S&Q shooting + 3:2 playback) and SD-card/`/setting` boot overrides (`OPENGATE.OFF` > `OPENGATE.PB` > `OPENGATE.ON`).
  - **Live zero-risk Cortex-A35 hardware run (`CT6_20261129T203646Z_fx3_og_live_test`, 0 flash writes):** `libopengate.c` executed all 3 modes (`OPEN_GATE_4K → PLAYBACK_ONLY → OFF`) on physical FX3 7.02 in `4.58 s` (`rc=0`, `0` errors), confirming live `/proc/self/maps` (`80.7 KB`, `1,066` lines), `dlsym` (`dmm_alloc`, `dmm_free`, `sen_dma_transfer`), `appFw.so` `native_mode()=4`, `/usr` free space (`23.4 MB`), `/setting` free space (`5.7 MB`), and `/proc/snsc_boot_time` warm-boot resume order (`Ir 094_res_all`).
  - **Upgraded boot hook to live-proven cold+warm slot `[51]` (`id=0x32f`, `libInfraGetVersion.so` passthrough) + C1 hold toggle:** `/proc/snsc_boot_time` proved `32f_GetVersion_res` runs at `400.811 ms` on every warm boot (whereas `libtestcmd_scn.so` has no `res:` hook and was only mapped via `libsencore.so` `NEEDED`). `libIMDB_patched.so` now changes only `"libInfraGetVersion.so"` → `"libopengate.so"`; stock `/usr/lib/libInfraGetVersion.so` stays untouched and is forwarded 100% via `dlopen`/`dlsym`, while `GetVersion_init`/`GetVersion_res` spawn a detached 1-shot background `pthread` (`og_boot_worker`) plus a lock-free `InfraInput::GetPhyKeyStatusCache` watcher (`og_c1_watcher_thread`) so holding **Custom Button 1 (`C1`, `0x000000a7`) for 1.5 s in Photo mode** toggles `OPEN_GATE_4K (1)` ↔ `PLAYBACK_ONLY (2)` (100% stock 16:9 rec + 3:2 playback) with red Tally LED confirmation (`0x905d0046`: 3 quick blinks = Open Gate, 1 long blink = Stock 16:9).
  - **19/19 Unicorn AArch64 checks PASS** (`emu/run_fx3_emu.py`) against real FX3 7.02 `im.elf`, `libIMDB_patched.so` (slot `[51]`), `appFw.so`, `cpapp-b.bin`, `av-cam.bin`, `libmpr.so`. **Still do NOT flash until physical UART/eMMC recovery hardware is proven.**

### Remaining Static/Runtime Unknowns (Explicit Boundaries)
- `libmpr.so` (3.4 MB) exceeded the 60 s headless Ghidra auto-analysis timeout; its MP4 header sites were verified via `objdump`, while full decompilation of its playback allocation path (`P29/P30`) remains deferred.
- `appFw.so`'s exact menu-item **disabled-check** dispatcher (counterpart to A7 IV's `0x1c14e6c`) and **menu setter/commit** callback slots on `0xa0`-byte records have not yet been traced via full Ghidra decompilation (75 MB binary).
- Exact boot-time ordering between `im.elf`'s `libIMDB.so` `init`/`resume` callbacks and coprocessor (`cpapp-b.bin`) readiness is inferred from `libIMDB.so` order (`[81]`..`[143]`..`[223]`) and would need one runtime check on hardware once a recovery cable exists.

### Hardware-Verified Permanent Architecture — Hibernation-Safe `/setting/opengated` + 503-Byte In-Place `/usr/bin/startBTCore.sh` (2026-11-29)
Live hardware testing on physical Sony ILME-FX3 Ver. 7.02 revealed three critical properties of Sony's `nflasha5` hibernation snapshot that led to a **zero-Sony-ELF-binary-modified** permanent architecture (`deploy_permanent/`):

1. **Why `libIMDB.so` and `rename()` edits on `/usr` don't survive wakes:**
   - Even after a battery pull, the FX3 boots by restoring the pre-baked 209 MB hibernation RAM snapshot (`nflasha5`), where `im.elf` (`pid 531`) wakes up with factory `libIMDB.so` already mapped in RAM.
   - Furthermore, `nflasha5` preserves kernel ext2 **dentry + inode slab state** (`filename → old inode # → old data block # + old i_size`) for `/usr` (`/dev/nflasha15`) while dropping clean file-backed page cache. Using `rename()` on `/usr` creates a new inode while `nflasha5` continues reading the **old** inode's block on disk.
   - **Solution:** Overwrite `/usr/bin/startBTCore.sh` (which runs at `~430 ms` on every single power-switch wake and battery pull) **strictly in-place** (`O_WRONLY`, no `O_TRUNC`, no `rename`, exact same 503-byte length, same inode, same ext2 data block) to launch a standalone ~30 KB daemon placed at **`/setting/opengated`** (`/dev/nflasha2` vfat RW, outside `/usr` ext2). Zero Sony ELF binaries are modified on flash and zero new files or inodes are added to `/usr`.
2. **Standalone root daemon (`/setting/opengated`) using only `libosal_uipc.so`:**
   - Loads only `/usr/lib/libosal_uipc.so` (zero `libsencore.so` or `libObj.so` dependency). Reimplements `dmm_alloc` (`0x61003c`), `dmm_free`, `sen_control_cache_cp` / `sen_control_dmm_cp` (`0x928a0770`), `/dev/pcidma` (`ioctl 0x40185001`), and direct `CIFInfraIndctr::SetState` (`0x807e002f`, LEDs `0x6a, 0x83, 0x67, 0xd2` with required `ptn=-1, kind=-1` wildcards) via pure kernel UIPC.
   - Reads `im.elf`'s live `*sysmode` (`appFw.so + 0x08226d90`) and live `InfraInput` button table (`libObj.so + 0x2cde48` → `[infra + 0xf0]` subscriber list → `0x50`-byte entries, key at `+0x04`, live state at `+0x14`) via read-only `/proc/<im_pid>/mem`.
   - **Live-captured FX3 `C1` physical keycode:** `0x00000066` (`0` released → `1` held; `0x000000a7` stays `0x7fffffff` unconnected on FX3 body). `im.elf` reallocates its `InfraInput` key array across warm wakes, so `opengated` refreshes the `0x66` address on every wake/re-apply and every 2 s while idle in Photo mode.
   - **Pure RAM runtime state:** `/tmp` is VFAT flash (`/dev/nflasha10`), so lock and status files live in `/tmp_wbshd/` (`tmpfs` RAM) to avoid flash wear and unmount kills.
3. **16:9 → Open Gate warm Movie-buffer crash-guard:**
   - `Open Gate 4K → Stock 16:9` switches cleanly live in Photo mode (**1 long red blink**).
   - Once Movie mode has run in Stock 16:9 (`sysmode == 3`), expanding back `16:9 → 3:2` over warm 16:9 Movie buffers causes the known upstream purple live view and watchdog reboot. `opengated` tracks `g_movie_in_pb` and, when toggling `16:9 → Open Gate` after filming 16:9, persists `OPEN_GATE_4K` to `/setting/open_gate.dat` and emits **3 quick red blinks** without hot-patching; flipping Power OFF → ON wakes cleanly in 3:2 Open Gate (**2 quick red blinks**).
   - Verified end-to-end on physical ILME-FX3 Ver. 7.02 (`38/38` guards, `598/598` sites, 0 foreign bytes, full round-trip 3:2 & 16:9 recording + in-camera playback + persistence across power-cycles).
4. **Hardware-Verified Custom LCD Boot Splash (`libObj.so` GRM Dual-Buffer OSD, 2026-11-30):**
   - Sony's `libObj.so` manages the live rear-LCD OSD via a double-buffered GRM screen singleton:
     - `grm = *(libObj.so + 0x2ce528)` → `scr = *(grm + 0x08)`
     - `sl0 = *(scr + 0x60)` (back/draw slot) and `sl1 = *(scr + 0x68)` (live front slot, swapped via `ldp/stp` at `0xf33ec`)
     - Each `0x20`-byte slot stores `BMP*` at `+0x00`, `im.elf` VA at `+0x10`, and DMA physical address at `+0x18` (e.g. `0x43feb5100` / `0x43ae96100`).
   - Pixel format hardware-verified on physical FX3 7.02 LCD: **`640×480` 16-bit `RGBA4444`** (`(R4<<12)|(G4<<8)|(B4<<4)|A4`, Red-Green-Blue channel order, top-down).
   - `opengated` optionally loads `/setting/opengate_boot.rle` (`OGB1` header + `(uint16_t count, uint16_t rgba4444)` RLE stream, uploaded via `deploy_permanent/set_boot_logo.command` with zero writes to `/usr`) and paints both physical buffers via cached `/dev/mem` (`O_RDWR`) `memcpy` + ARM64 `dc cvac` + `dsb sy` (~1.2 ms/frame, repainted every 4 ms for ~2 s so `im.elf`'s 30 Hz HUD redraw does not flicker through, with immediate abort/restore on Movie mode).
   - Note: SD/CFexpress cards are not mounted in Linux `/proc/mounts` on FX3 7.02 (accessed directly by `im.elf` over `/dev/mmcb1`), so storing the ~10 KB RLE splash on `/setting` keeps it persistent across card swaps and in-camera formats.
5. **Hardware-Verified Anamorphic De-Squeeze + Full Autofocus + Standard IBIS (`cpapp-b.bin`, 2026-11-30):**
   - Sony's built-in menu De-Squeeze Display triggers `appFw.so` `HAITA` (`PRM_de_squeese_disp_for_haita`, `FUNC[42..44]`) which forces Manual Focus and disables AF frames (`0x128438`).
   - Instead, keeping Sony's menu De-Squeeze Display **OFF** and patching only `cpapp-b.bin` `0x1df7b8` (`mov.w lr, #num`) / `0x1df7bc` (`movs r0, #den`) + the 9 AF/Eye-AF/Tracking frame table rects (`0xd2e510`, `0xd2e588`, `0xd2e600` rows 0/1/2) gives true rear-LCD anamorphic de-squeeze (`1.33×` `1/2`, `1.50×` `4/9`, `1.60×` `5/12`, `1.65×` `40/99`, `1.80×` `10/27`, `2.00×` `1/3`) while **AF-C, Eye AF, Touch Tracking, Focus Peaking, and Standard 5-axis IBIS all remain 100% active** and pass Sony's `0x128438` focus-frame validator `[1, 1, 1]` with pixel-aligned AF boxes.
   - Integrated into `/setting/opengated` via short-tap `C1` (< 0.5 s in Photo mode) with persistence in `/setting/open_gate_dsq.dat` and centered `640×480` `RGBA4444` OSD toast pills.
6. **IMX510 Sensor Full-Height Frame-Rate Ceiling Proof (2026-11-30):**
   - Sony's `T.tim` timing rows follow the exact relation `(HMAX + E/P) × VMAX × fps = 36,000,000.000 Hz` (`mode 12` `0x8c0` = `23.98p/24p`, `mode 10` `0x820` = `29.97p/25p` at 1× or `59.94p/50p` at 2× in 10-bit `col 11`).
   - Live RAM-only test opening `col 11` (`MODE_SEL = 0x21`) window rows `6/7/24/42` (`0xf09ff3`, `0xf0a003`, `0xf0a113`, `0xf0a233` → `0x16, 0x00, 0x00, 0x00`) with 10-bit `PAIR` link words (`283/283` sites verified) proved `MODE_SEL = 0x21` is hard-cropped to `2392` lines inside IMX510 sensor microcode (24p still output 16:9 top-aligned with 440 magenta lines below).
   - Among all 12 IMX510 register columns, the fastest full-height `4240 × 2832` ROM mode is `col 1` (`0xe011`, 12-bit, `HMAX=312, VMAX=3140`), giving a physical full-height readout ceiling of **`36.75 fps`** (`23.98p / 25p / 29.97p` fit; `59.94p` exceeds `col 1` hardware readout speed).
7. **Native 4.2K (`4224 × 2816`) 3:2 Open Gate, Coprocessor DMM Re-Carving & `CAM_VD_SEQUENCE` Findings (2026-12-01 – 2026-12-02):**
   - **Geometry & Codec Fit:** `4224 × 2816` (`66×64 × 44×64`, exact `3:2`, 99.62% × 99.44% of `4240 × 2832`) satisfies 32-px macroblock alignment, splits evenly across dual encoder cores (`1408` rows/core), and passes Unicorn emulation across all `432/432` `libmpr.so` MP4/stsd/PROF configs (`combs 0, 2, 5, 7, 9`, `PAR=1:1`).
   - **Coprocessor DMM Arena (`cpapp-b.bin`):**
     - Global unit pool pointer at `0x013f8b30` (`0x580` = 1408 objects × `0x50` = 80 bytes); layout index table at `0x01f7d968` (`u16[lid]`), layout header table at `0x01da7968` (stride `0x50`: `+0` child ptr, `+8` parent key, `+0xc` layout id).
     - Parent arena `key=0x39` (`106.95 MB`): layout `0x2a` (`uid 0x2d9 / key 0x3f1`, movie encode output) re-carved in RAM from `8 × 13.27 MB (0xca8000)` to `7 × 15.27 MB (0xe90000)` + `rec[7]` terminator (`type=4, key=0xffffffff`), fitting inside the existing parent arena.
     - Layout `0x46` (`uid 0x498 / key 0x5f2`, 8K decode YC for playback) mapped at `idx=69` (`2 × 53.08 MB`), with unused slack available at `0x01f8d3cc` for 7-unit playback re-carving.
   - **Hardware-Verified 4.2K Recording (RAM-only):** Verified on physical ILME-FX3 Ver. 7.02 across XAVC HS 4K, XAVC S-I 4K, and XAVC S 4K (`4224 × 2816`, 540 frames, 0 decode errors) when applied post-boot over a running 3.8K session (`318` sites + `layout 0x2a`).
   - **`libmpr.so` Width-Whitelist Relaxation (`+3` sites, `318 → 321`):** Relaxed `0x10af5c..68` (`7680 → 4224`), `0x221508`, `0x222b24`, `0x222f04`, `0x222f50`, and `0x2230dc` (`b.eq`/`b.ne` → `b.hs`/`b.lo`) so `libmpr.so` accepts `4224` alongside `1920/3840/4096`.
   - **Coprocessor `CAM_VD_SEQUENCE` Crash Anatomy (`cp_kprint` @ `0x000e0000`):**
     - `0x00409380` polls `CamCoreL0` output (`blx 0x524324`); on missed frame prints `FW: Lost CamCoreL0 out` and sets `0x0147d273 = 1`.
     - `0x00409220` increments counter `0x013d7258`; at `>= 11` consecutive missed VSYNCs prints `FW: S-Ele Refresh ng force exception` and executes deliberate `str r0, [r0]` null-deref at `PC = 0x004092a6` (hard reboot).
     - `LiroSeq` parameter structs mapped at `0x010a7de0` (requested) and `0x0117beb0` (current), including `is_on_movie` (`+0xbd8`), `DROLevel` (`+0x294`), `wb_mode` (`+0x9fc`), and `color_mode` (`+0xa04`).
   - **Open Issue (Isolated 2026-12-02):**
     - Turning **SteadyShot = Off** (`is_on_movie = 0`) eliminated the `Lost CamCoreL0 out` reboot in **3.8K (`OG_ENABLE_4224=0`)** completely (Movie mode switches and records cleanly).
     - Boot-time **4.2K (`opengated` v2.2)** still triggers the same Movie-mode reboot even with `SteadyShot = Off`, isolating the remaining delta to boot-time 4.2K application (`321`-site overlay / `layout 0x2a` timing vs post-boot `318`-site apply).
     - Daemon bugs fixed along the way: `ctx_open` 2-page `mmap` (prevents `0xd80` overrun), skipping 128 KB DMM pool DMA scan during boot/wake, and exact `0x580 × 0x50` DMM unit-object stride.
8. **Deep Architecture Audit: Why 4K 120p Works, Why 60p/S&Q Full-Res Open Gate Hits IMX510 Silicon, & How 5.7K/4.2K Work (2026-12-02):**
   - **Why the Encoder & Bus Are *Not* the Bottleneck for 60p / S&Q 60→24p:**
     - Stock FX3 4K 120p (`3840 × 2160 @ 119.88p`) already pushes **`994.3 Mpx/s`** through the dual-core encoder (`av-cam.bin` `UseCore = 2`, `f04 = 120` descriptors `#50..159`, `#409..453`). By comparison, 3.8K Open Gate 60p is only `589.2 Mpx/s` (59% of 120p) and 4.2K Open Gate 60p is `713.0 Mpx/s` (72% of 120p).
     - The hard bottleneck is **IMX510 sensor readout microcode**, NOT encoder or card bandwidth.
   - **Complete 12-Column IMX510 Sensor Matrix (`0x00f09f84`, 489 rows, 36 MHz tick):**
     - `col 1` (`MODE_SEL = 0x01`, 12-bit, `0xe011`): **Only fast full-height `4240 × 2832` ROM mode.** Reads 1 row/line at `HMAX = 312` (`8.67 µs`), `VMAX = 3140` → **`36.75 fps` hard ceiling** (~26 ms rolling shutter).
     - `col 11` (`MODE_SEL = 0x21`, 10-bit, `0x820/0x8c0`): Reads **2 rows per line** at `HMAX = 266` (`7.39 µs`), delivering `4240 × 2392` at 60p — but `0x21` hard-crops height to `2392` lines inside IMX510 silicon (confirmed live on FX3 7.02 & A7S III 5.01).
     - `col 3` (`MODE_SEL = 0x23`, 10-bit, `0x7e0/0x7e2`): **How FX3 4K 120p works.** Reads **2 rows per line** at `HMAX = 256` (`7.11 µs`) on a 10% cropped `3840 × 2160` window (`VMAX = 2340` → `120.2 fps`, `995 Mpx/s`). Differs from `col 11` in only 8 register rows (`MODE_SEL 0x23`, window companions, and 3 registers at `0x0f74/0x0f9c/0x0fa0`); like `0x21`, its `2160`-line window is fixed inside IMX510 mode microcode.
     - `col 2` (`MODE_SEL = 0x1a`, 12-bit, `0x5020/0x5002`): **2×2 binned full-sensor 3:2 Open Gate (`2120 × 1416`)** at `HMAX = 273` (`7.58 µs`), **up to ~89 fps** (`12-bit`, zero crop, exact 3:2 full-frame FOV). Only viable native IMX510 sensor mode for **60 fps / S&Q 60→24p full-frame 3:2 Open Gate** (recordable at `2112 × 1408` or upscaled in the BIONZ XR scaler to `3840 × 2560`, 18–59% of 120p encoder load).
     - `col 10` (`MODE_SEL = 0x10`, 10-bit, `0x5400`): 3×3 binned full-sensor 3:2 (`1412 × 938`) up to `120 fps`.
   - **Why A7 IV / FX2 / A7C II Achieve 5.7K–6.9K (ArcaneLantern GitHub):**
     - Those bodies use a **33 MP (`7008 × 4672`) IMX710** sensor (2.75× FX3's 12.1 MP `4240 × 2832` IMX510), so `5760 × 3840` (5.7K) and `6912 × 2880` (6.9K) are downscaled from 7K sensor pixels, still capped at **24p/25p/30p** (never 60p).
   - **Upstream FX3 `4224 × 2816` (`H5`/`D16`/`K16`/`K19`/`R19`) Key Delta vs Our `opengated` v2.2:**
     - Upstream's `4224 × 2816` design swaps `L5` (`4240 × 2392` first scaler + `16/19` ratio) for **`H5` (`ogh2816_fx3_v1`: 1:1 `4240 × 2816` first scaler from row 8 + `27/32` ratio → exact `4240 2816 8 0 4224 2816 0 0 0 0`)**, enlarges **`layout 0x28`** alongside `layout 0x2a` (`7 × 14,942,208 B` = `0xe40000`), and offers **`R19` 300/340 Mbps + Level 6.1** (and notes `av-cam.bin` also carries unused `5760 × 3240` and `7680 × 4320` HEVC descriptors from the A1/A7 IV shared codebase).
   - **Other Unpacked Firmware Files Audited (`nflasha3`, `nflasha8`, `nflasha15`):**
     - `codec/vcd_firmware_imola2.bin` (10.9 MB, shared Imola2 dual-core encoder/decoder DSP firmware), `nflasha8/DmmCfg.bin` (43 KB DMM layout definitions), `sabin/sa_sabin_cp_cam_post.bin` (1.9 MB ISP post-processing), `sabin/spica_cetus_mov_*_tap_*.bin` (scaler filter taps), and `scenario/CAMERA_SCN_MOVIE_REC_START.so` (69 KB). None bypass the IMX510's silicon `MODE_SEL` row-rate limit.
9. **Hardware-Verified Breakthroughs on Physical ILME-FX3 7.02 (2026-12-03):**
   - **First-Ever FX3 Full-Frame 3:2 Open Gate S&Q 60fps → 24p (`C9991.MP4`):**
     - Routed Sony's native 1-stripe 12-bit HD 120p mode (`0xae0`, idx 22) to IMX510 `col 2` (`MODE_SEL 0x1a`, 2×2 binned full-sensor 3:2 `2120 × 1416`, 12-bit) at `H=273, V=2198, P=157, E=39` (`59.9401 fps` exact), with `0xbb6c70` expanded to `2120×1416 → 1920×1280`, `stored_record[22]` (`0x1fdf35c`) vertical ratio set to `27/16` (`2 × 27/32`), HD output sizes `0x13c31e8`/`0x13c31f8` → `1920×1280`, and HD `av-cam.bin`/`libmpr.so` patched to `1920×1280`.
     - Verified on physical FX3 (`C9991.MP4`): `1920 × 1280` exact 3:2 (`SAR 1:1`, `DAR 3:2`), H.264 High 4:2:2 10-bit (`yuv422p10le`), Level 5.0, `46.9 Mbps`, `captureFps=59.94p → formatFps=23.98p` (`588` frames, `24.5s`), **zero black bars (`y = 0..1279` full edge-to-edge active pixels)**, exact full-frame 3:2 FOV matching 4.2K.
     - Note: S&Q HD `60fps` menu selects `0xb20` (stock 16:9 → 100px letterbox bars, `C9990.MP4`); S&Q HD `120fps` menu selects `0xae0` → `col 2` `59.94 fps` edge-to-edge 3:2 (`C9991.MP4`).
   - **4.2K (`4224 × 2816`) @ 300 Mbps (`R19`, Level 6.1) Hardware Proof & Crash Isolation (`C9992.MP4`):**
     - Isolated the Movie-entry crash in `42k_v3` to the two untested upstream pieces (`H5` picture records & HD `layout 0x28` at `0x1f82a00`).
     - Reverting to hardware-proven `L5` (`ogsq_fx3_v2`, 24p/25p/30p) + `layout 0x2a`-only (`0x00e90000 × 7` + terminator) + `R19` (`300/340 Mbps`, Level 6.1, `CD=0x477 LD=0x486 multi=0x474 ES=0x47a`) + XAVC S-I 4K recorded cleanly on physical FX3 (`C9992.MP4`): **`4224 × 2816`**, HEVC 4:2:2 10-bit (`yuv422p10le`), Level 6.1 (`183`), **`300.36 Mbps`**, `300` frames (`12.5s`), full edge-to-edge active pixels (`y = 0..2815`).
     - Rebuilt `opengated` v3.1 (`libJit_fx3_install.so` = `57,768 B <= 65,520 B`, 15/15 USB safety pass) matching `C9992.MP4` byte-for-byte.

