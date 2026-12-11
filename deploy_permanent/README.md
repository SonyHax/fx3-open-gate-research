# Permanent Open Gate 4K + 3:2 Playback for Sony ILME-FX3 (Ver. 7.02)

> **Sony ILME-FX3 Firmware Ver. 7.02 ONLY — Provided "AS IS" Under [MIT License](../LICENSE).**
> Not affiliated with or endorsed by Sony Corporation. Do **not** run on any other camera model or firmware version. All installer SHA-256 guards verify exact FX3 7.02 files and will refuse to write if anything mismatches, but any flash modification carries inherent risk of permanent hardware damage ("bricking") and voids manufacturer warranties. Zero Sony firmware files, binaries, scripts, or keys are redistributed here. Use strictly at your own risk.

## What this gives you (hardware-verified on physical ILME-FX3 Ver. 7.02)
- **Automatic boot-time 3:2 Open Gate recording + in-camera 3:2 playback** (`3840×2560` / `4240×2832` in XAVC HS 4K, XAVC S 4K, and XAVC S-I 4K at 24p/25p/30p) across normal power-cycles and battery pulls.
- **Zero Sony ELF binaries modified on flash:** `/usr/lib/libIMDB.so`, `appFw.so`, `av-cam.bin`, `cpapp-b.bin`, and `libmpr.so` remain **100% factory stock** on disk and are patched only in RAM at boot.
- **Hibernation-safe architecture:**
  - Standalone ~30 KB root daemon installed to `/setting/opengated` (`/dev/nflasha2` vfat RW, outside `/usr` ext2; lock/status live in pure RAM `/tmp_wbshd`).
  - Only **one** file on `/usr` is touched: `/usr/bin/startBTCore.sh` (503 bytes) is overwritten **strictly in-place** (`O_WRONLY`, no `rename`, exact same inode/block/503-byte length) so Sony's `nflasha5` hibernation snapshot always reads the updated script fresh from disk on every wake (`~430 ms`).
  - Pre-flight live 7-subsystem self-check gate executes `/setting/opengated --self-check` on the live camera (verifying `libosal_uipc.so`, `im.elf` maps, `*sysmode`, live C1 `0x66` pointer, all `38/38` firmware guards, and direct UIPC Tally LEDs) **before** touching `/usr`.
- **In-camera `C1` button controls + live OSD status pills + red Tally LED feedback:**
  - Tip: In the FX3 menu, set **Custom Key (Still) → C1** to **Not Set** so tapping/holding `C1` in Photo mode doesn't pop up a Sony warning.
  - **Short-tap `C1` (< 0.5s) in Photo mode (Open Gate armed) — Anamorphic De-Squeeze + Full Autofocus + Standard IBIS:**
    - Cycles live through 7 hardware-verified ratios (`OFF (3:2)` → `1.33X + AF` → `1.50X + AF` → `1.60X + AF` → `1.65X + AF` → `1.80X + AF` → `2.00X + AF`), persists your choice to `/setting/open_gate_dsq.dat` across reboots, and flashes a 1-second centered OSD pill right on the FX3 LCD showing the active ratio.
    - **Keep Sony's built-in menu "De-Squeeze Display" set to OFF:** because the ratio and all 9 AF/Eye-AF/Tracking frame rectangles (`cpActAfWindow` / `cpActTrackingFrame`) are patched directly in `cpapp-b.bin` RAM while Sony's UI stays in normal mode, **AF-C, Human/Animal/Bird Eye AF, Touch Tracking, Focus Peaking, and Standard 5-axis IBIS all stay 100% unlocked and aligned pixel-for-pixel** on the de-squeezed LCD.
  - **Long-hold `C1` (~1.5s) in Photo mode — Open Gate 3:2 ↔ Stock 16:9 toggle:**
    - **2 quick red Tally blinks + `OPEN GATE 3:2 ON` pill:** Open Gate 4K + 3:2 playback armed (automatically restores your saved De-Squeeze ratio).
    - **1 long red Tally blink + `STOCK 16:9 + 3:2 PB` pill:** Instant live switch to **Stock 16:9 (+ 3:2 playback)** for 60p/120p/S&Q (no reboot required; your 3:2 clips still play back in-camera).
    - **3 quick red Tally blinks + `REBOOT FOR 3:2` pill:** Crash-guard when returning `16:9 → Open Gate` after filming in Stock 16:9 on this wake (saves Open Gate 4K cleanly to `/setting/open_gate.dat` without hot-patching over warm 16:9 Movie buffers; flick Power **OFF → ON** in Photo mode for clean 3:2).
- **Emergency SD/CFexpress card overrides** (drop an empty file in the root of either card before powering on):
  - `OPENGATE.OFF` — highest priority; boots 100% stock (no patches applied).
  - `OPENGATE.PB` — forces Stock 16:9 recording with 3:2 playback enabled.
  - `OPENGATE.ON` — forces Open Gate 4K + 3:2 playback.
- **Optional custom LCD boot splash (`/setting/opengate_boot.rle`):**
  - Displays any custom graphic (PNG/JPG/BMP/WebP/SVG, converted to a compact ~10 KB `640×480` 16-bit `RGBA4444` RLE file) cleanly on the FX3's live LCD for ~2 seconds on every Photo-mode boot/wake right after Open Gate arms — then restores the normal viewfinder OSD cleanly.
  - Stored in `/setting/opengate_boot.rle` (survives SD/CFexpress card swaps and in-camera formatting; works with no cards inserted). If no logo file is installed, boot stays 100% stock.
  - Upload or remove anytime via `deploy_permanent/set_boot_logo.command` (`set_boot_logo.py`) with **zero writes to `/usr`**.
- **1-click stock uninstaller:** Restores `/usr/bin/startBTCore.sh` strictly in-place back to exact 503-byte factory stock (SHA-256 verified), removes `/setting/opengated`, `/setting/open_gate.dat`, `/setting/open_gate_dsq.dat`, and `/setting/opengate_boot.rle`, and remounts `/usr` read-only.

## Prerequisites
1. **Sony ILME-FX3 on Firmware Ver. 7.02** with USB Connection set to **Mass Storage** and a charged battery.
2. A local clone of **[ArcaneLantern/fx3-open-gate-test](https://github.com/ArcaneLantern/fx3-open-gate-test)** placed next to this repository (with its macOS/Windows USB Python environment already set up — verify `check_readonly` works first!).
3. Your own locally unpacked FX3 Ver. 7.02 `BODYDATA.DAT` (extracted with `fwtool.py` from Sony's official 7.02 update so `0700_part_image/dev/nflasha15_unpacked` exists).
4. Python 3.10+ with `ziglang` installed (`pip install ziglang`) to cross-compile the AArch64 binaries locally.
5. *(Optional, for custom boot splash only)* `ffmpeg` in `PATH` (`brew install ffmpeg` on macOS).

## Step 1 — Build locally from source (no Sony binaries redistributed)

**macOS 1-click guided build (easiest):**
Double-click `deploy_permanent/setup_and_build.command`. It clones `ArcaneLantern/fx3-open-gate-test` beside this repo if missing, lets you drag-and-drop your unpacked FX3 7.02 folder, installs `ziglang` into a local `.venv`, compiles all binaries, verifies SHA-256s, and runs all 3 offline simulated USB selftests.

**Manual CLI build (macOS / Linux / Windows):**
```bash
# From the repository root:
python3 -m venv .venv
.venv/bin/pip install ziglang

export FX3_UNPACKED_DIR=/path/to/unpacked/firmware.tar_unpacked/0700_part_image/dev
export FX3_KIT_DIR=/path/to/fx3-open-gate-test

# Generates emu/build/fx3_sites.h, compiles opengated + guarded USB installers,
# verifies freestanding C SHA-256 against Python hashlib, and pins SHA-256s in run_deploy.py:
.venv/bin/python deploy_permanent/build_deploy.py
```

## Step 2 — Run offline simulated USB selftests
```bash
# Use the Python venv from fx3-open-gate-test (has pyusb / PMCA-RE):
"$FX3_KIT_DIR/macos/.venv/bin/python" -I -B deploy_permanent/run_deploy.py install --selftest
"$FX3_KIT_DIR/macos/.venv/bin/python" -I -B deploy_permanent/run_deploy.py uninstall --selftest
"$FX3_KIT_DIR/macos/.venv/bin/python" -I -B deploy_permanent/run_deploy.py status --selftest
```
All three must print `PASS  simulated FX3 ... + 15/15 USB safety refusals passed`.

## Step 3 — Install on your FX3 Ver. 7.02
1. Put your FX3 in **Photo mode** (`Still`), power-cycle **OFF → ON**, plug in USB-C, and wait ~3 seconds until **"Mass Storage"** appears on the LCD.
2. **macOS:** Double-click `deploy_permanent/install_permanent.command` (or run from Terminal with `FX3_KIT_DIR` exported if `fx3-open-gate-test` isn't in the sibling folder).
   **Linux / Windows:** Run `run_deploy.py install --go` with the `fx3-open-gate-test` Python environment (elevated/sudo if required for USB takeover).
3. Confirm the output ends with:
   - `LIVE_SELFCHECK_GATE: PASS` (`6_guards: ok=38/38 fail=0`)
   - `OUTCOME: PERMANENT_INSTALL_DONE`
   - `remount /usr RO rc=0`
   and the camera's red Tally LEDs blink twice.
4. Unplug USB-C, flip FX3 **OFF → ON** in **Photo mode**, and wait ~2 seconds for **2 quick red Tally blinks**. Switch to Movie mode (4K 24p/25p/30p) — you are in full 3:2 Open Gate with in-camera 3:2 playback.
   - **Tip on power-cycling:** Power OFF → ON with the mode switch in **Photo** so `opengated` patches before Movie mode initializes. If you accidentally reboot with the switch left in **Movie**, `opengated` safely holds off while live Movie mode is active (16:9); simply flick to **Photo** for ~2 seconds until the 2 red blinks fire, then switch back to Movie.
   - **First Movie preview note:** If the live preview briefly appears purple on the first Photo → Movie transition, tap **REC** once (or open/close Playback) to reset the preview buffer — recording and subsequent previews are clean 3:2.

## Step 4 (Optional) — Upload or clear a custom boot splash logo
Once `opengated` is installed, you can set any local PNG, JPG, BMP, WebP, or SVG as a ~2-second custom LCD boot splash (hardware-verified `640×480` 16-bit `RGBA4444` over dual GRM OSD buffers using fast cached `memcpy` + ARM64 `dc cvac`):

**macOS 1-click uploader (easiest):**
1. Power the FX3 **OFF → ON** in **Photo mode**, plug in USB-C, and wait ~3 seconds for Mass Storage.
2. Double-click `deploy_permanent/set_boot_logo.command`, drag and drop any image onto the Terminal window, and press Return (answer `y` to invert if your image is a dark logo on a transparent PNG).
3. Unplug USB-C and flip FX3 **OFF → ON** in **Photo mode** — your custom splash appears right after the 2 red Tally blinks and then restores the normal viewfinder OSD.
4. To remove the boot splash later, double-click `set_boot_logo.command` and type `clear`.

**Manual CLI (macOS / Linux / Windows):**
```bash
# Offline encode + compile + 15/15 USB safety selftest (does not touch camera):
.venv/bin/python deploy_permanent/set_boot_logo.py /path/to/your_logo.png --build-only

# Upload to connected FX3 (writes ONLY /setting/opengate_boot.rle, 0 writes to /usr):
sudo FX3_KIT_DIR=/path/to/fx3-open-gate-test \
  .venv/bin/python deploy_permanent/set_boot_logo.py /path/to/your_logo.png --go
# Optional flags: --invert (for black-on-transparent PNGs), --scale 0.58, --bg black, --preview /tmp/preview.png

# Remove the boot splash from /setting:
sudo FX3_KIT_DIR=/path/to/fx3-open-gate-test \
  .venv/bin/python deploy_permanent/set_boot_logo.py --clear --go
```

## Checking status or uninstalling
- **Read-only live status (0 flash writes):**
  Run `deploy_permanent/check_status.command` (or `run_deploy.py status --go`) to inspect `/tmp_wbshd/opengated_status.txt` (including `splash=...` diagnostics) and `/proc/mounts`.
- **Restore 100% factory stock:**
  Put the FX3 in **Photo mode**, power-cycle OFF → ON, plug in USB-C, and run `deploy_permanent/uninstall_permanent.command` (or `run_deploy.py uninstall --go`). Confirm `OUTCOME: PERMANENT_UNINSTALL_DONE (100% stock)`. (If you also installed a custom boot splash, run `set_boot_logo.py --clear --go` to remove `/setting/opengate_boot.rle`.)
