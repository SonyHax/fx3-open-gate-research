# Sony ILME-FX3 (Ver. 7.02) Open-Gate & 3:2 Playback Research

> **Sony ILME-FX3 Firmware Ver. 7.02 ONLY — Source-Only Research (MIT License)**
>
> - **Not affiliated with or endorsed by Sony Corporation.** All Sony trademarks (`Sony`, `ILME-FX3`, `Cinema Line`, `XAVC`) are used solely to identify hardware compatibility.
> - **Zero Sony binaries, scripts, firmware files, or encryption keys are redistributed here** — you build locally from your own unpacked Sony FX3 7.02 `BODYDATA.DAT` and a local clone of [ArcaneLantern/fx3-open-gate-test](https://github.com/ArcaneLantern/fx3-open-gate-test). Even the 503-byte in-place `startBTCore.sh` wake hook is derived dynamically from your own unpacked file at build time.
> - **Use at your own risk — NO WARRANTY (see [LICENSE](LICENSE)).** Writing to camera flash carries inherent brick risk and voids manufacturer warranties. All SHA-256 and live pre-flight checks reduce risk, not eliminate it.
> - **Prefer volatile RAM-only testing first?** Use [ArcaneLantern/fx3-open-gate-test](https://github.com/ArcaneLantern/fx3-open-gate-test); pulling the battery restores 100% stock immediately.

## v3.3 Capabilities (`opengated` — ~51 KB standalone daemon, 0 Sony ELFs altered on flash)
- **3.8K Open Gate (`3840×2560`, 3:2, default boot):** 24p/25p/30p in XAVC HS/S/S-I 4K, SteadyShot = Off, in-camera 3:2 playback ON.
- **Native 4.2K Open Gate (`4224×2816`, 3:2, 300 Mbps R19 Level 6.1):** Hold `C1` (1.5s) in Photo from 3.8K; 24p/25p/30p, SteadyShot = Off, select `100M+` in menu for 300 Mbps (340M peak) via coprocessor DMM layout `0x2a` re-carving (`7×15.27 MB`).
- **S&Q 60→24p Full-Frame 3:2 (`1920×1280`, 10-bit 4:2:2):** Hold `C1` (1.5s) in Photo from 4.2K; switch to S&Q, `XAVC S HD` or `XAVC S-I HD`, Rec `24p` (or `25p` PAL), **S&Q Frame Rate = `120fps`** (routes `0xae0` → IMX510 `col 2` at exact 59.94 fps full-frame 3:2, zero black bars), SteadyShot = Off.
- **Stock 16:9 + 3:2 Playback:** Hold `C1` (1.5s) in Photo from S&Q for instant live 4K 60p/120p + full IBIS while keeping in-camera 3:2 playback.
- **Anamorphic De-Squeeze + Full AF (7 ratios):** Short-tap `C1` (< 0.5s) in Photo (3.8K/4.2K active) with Sony Menu De-Squeeze Display = **Off** (`OFF → 1.33× → 1.50× → 1.60× → 1.65× → 1.80× → 2.00×`).
- **Optional custom LCD boot splash (`/setting/opengate_boot.rle`, 0 writes to `/usr`)** & **6 SD/CFexpress overrides** (`OPENGATE.OFF` > `.PB` > `.SQ60` > `.3840/.38K` > `.4224/.42K` > `.ON`).

## What is in this repo

1. **[deploy_permanent/](deploy_permanent/)** — **Hardware-verified permanent Open Gate 4K + 3:2 playback daemon & guarded USB installer** (see [deploy_permanent/README.md](deploy_permanent/README.md) for full build, install, usage, and uninstall instructions):
   - **`opengated.c`** (~30 KB standalone AArch64 root daemon at `/setting/opengated`):
     - Applies all 598 sites / 38 guards (`L5 + L16 + L19v2 + S16 + I19` + `avdec32_fx3_v1` VIPT playback fix) strictly in RAM using only `/usr/lib/libosal_uipc.so`, `/dev/pcidma`, `/dev/mem`, and `/proc/<im_pid>/mem`.
     - **Hibernation-safe wake:** Launched at `~430 ms` on every power-switch wake and battery pull by an exact **503-byte in-place** `/usr/bin/startBTCore.sh` (same inode, same ext2 data block, same size — immune to Sony's `nflasha5` hibernation dentry/inode cache). Uses pure RAM `/tmp_wbshd` for lock/status and auto-reapplies if `av-cam.bin` (`0xbf8e70`) reloads to stock.
     - **Live `C1` button (`0x00000066`) controls + OSD status pills + red Tally LED feedback (`0x6a, 0x83, 0x67, 0xd2`):**
       - **Short-tap `C1` (< 0.5s) in Photo mode (Open Gate armed):** Cycles live through **Anamorphic De-Squeeze + Full Autofocus + Standard IBIS** ratios (`OFF (3:2)` → `1.33×` → `1.50×` → `1.60×` → `1.65×` → `1.80×` → `2.00×`), persists to `/setting/open_gate_dsq.dat`, and flashes a 1s centered OSD pill on the rear LCD. Leave Sony's menu De-Squeeze Display **OFF** so AF-C, Eye AF, Touch Tracking, and Standard IBIS all work simultaneously with pixel-aligned AF boxes.
       - **Long-hold `C1` (1.5s) in Photo mode:** Toggles **Open Gate 3:2 ↔ Stock 16:9 (+ 3:2 playback)** with crisp OSD pills alongside Tally blinks (**2 quick blinks** = Open Gate ON, **1 long blink** = Stock 16:9 for 60p/120p/S&Q, **3 quick blinks** = crash-guard saved, flip Power OFF→ON for clean 3:2).
     - **Optional custom LCD boot splash (`/setting/opengate_boot.rle`):** Displays any user-supplied PNG/JPG/BMP/SVG cleanly on the FX3's `640×480` 16-bit `RGBA4444` dual GRM OSD buffers (`memcpy` + ARM64 `dc cvac`, ~2s on Photo-mode boot/wake, instant abort on Movie mode, zero writes to `/usr`, survives SD card swaps/formats). Completely disabled when no logo file is installed.
     - **SD/CFexpress emergency overrides:** `OPENGATE.OFF` (100% stock) > `OPENGATE.PB` (16:9 rec + 3:2 playback) > `OPENGATE.ON` > `/setting/open_gate.dat`.
   - **`installer.c`** — Guarded installer & 1-click stock uninstaller with a live 7-subsystem pre-flight gate (`/setting/opengated --self-check`) before writing `/usr`.
   - **`logo_uploader.c`**, **`set_boot_logo.py`**, and **`set_boot_logo.command`** — Optional 1-click custom boot-logo encoder (`OGB1` RGBA4444 RLE) and uploader/clearer targeting only `/setting/opengate_boot.rle` (0 writes to `/usr`).
   - **`status_check.c`** — Read-only live status & boot-splash diagnostic (0 flash writes).
   - **`build_deploy.py`**, **`run_deploy.py`**, and macOS `.command` launchers (`setup_and_build.command`, `install_permanent.command`, `uninstall_permanent.command`, `check_status.command`, `set_boot_logo.command`).

2. **[playback_fix/](playback_fix/)** — Generator, ARM64 machine-code emulator, and ELF E2E test harness for **`avdec32_fx3_v1`** (hardware-verified on physical ILME-FX3 7.02 for XAVC HS 4K 10-bit HEVC, XAVC S-I 4K 10-bit All-Intra 4:2:2, and stock 16:9 clips).

3. **[MAP.md](MAP.md)** — Static and live-hardware architectural map of Sony ILME-FX3 Ver. 7.02 (`im.elf`, `nflasha5` hibernation snapshot caching, `libosal_uipc.so`, `/dev/pcidma`, `InfraInput` live key table, `CIFInfraIndctr` UIPC protocol, `appFw.so`, `av-cam.bin`, `cpapp-b.bin`, `libmpr.so`, and `DmmCfg.bin`).

4. **[emu/](emu/)** — Earlier in-process `libIMDB.so` prototype + **19/19 Unicorn AArch64 emulation testbench** (`emu/gen_sites.py`, `emu/libopengate.c`, `emu/run_fx3_emu.py`) used to validate all 598 sites, 38 guards, and rollback logic offline before touching physical hardware.

## Quick start
- **To build and install permanent Open Gate + 3:2 playback on FX3 7.02:** Follow **[deploy_permanent/README.md](deploy_permanent/README.md)**.
- **To run the offline Unicorn AArch64 emulation suite (19/19 checks):**
  ```bash
  python3 -m venv .venv && .venv/bin/pip install unicorn pyelftools ziglang
  export FX3_UNPACKED_DIR=/path/to/unpacked/firmware.tar_unpacked/0700_part_image/dev
  export FX3_KIT_DIR=/path/to/fx3-open-gate-test

  .venv/bin/python emu/gen_sites.py
  .venv/bin/python -m ziglang cc -target aarch64-linux-gnu -std=gnu11 -O2 -Wall -Wextra -Werror \
    -fPIC -shared -fvisibility=hidden -nostdlib -ffreestanding \
    -fno-stack-protector -fno-builtin -fno-asynchronous-unwind-tables \
    -Wl,-soname,libopengate.so -Wl,-z,max-page-size=4096 \
    emu/libopengate.c -o emu/build/libopengate.so
  .venv/bin/python emu/run_fx3_emu.py
  ```

## Credits
Built on [ArcaneLantern/fx3-open-gate-test](https://github.com/ArcaneLantern/fx3-open-gate-test) and [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE).
