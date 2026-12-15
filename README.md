# Sony ILME-FX3 (Ver. 7.02) Custom Feature Suite

Complete source code, build scripts, and hardened USB launchers for custom Sony **ILME-FX3 (Firmware Ver. 7.02)** capabilities:

| Module | Directory | Mode | What it does |
|---|---|---|---|
| **Internal 4.2K CinemaDNG RAW (v3.4)** | `internal-raw/` | 100% RAM-only | Uncompressed 16-bit Linear 4.2K (`4288×2408`, 23.976 fps, zero-drop) directly to Slot-2 CFexpress Type A (`exFAT`/`FAT32` multi-clip `FX3POOL3`), plus DaVinci Resolve DNG + 24-bit WAV unpacker |
| **Permanent Suite (`opengated`)** | `permanent-suite/` | Persistent (reversible) | Permanent 3:2 Open Gate + in-camera 3:2 playback, anamorphic de-squeeze, custom boot splash, live false color / waveform / exposure / WB overlays, permanent hibernation-safe USB-C 3.0 SSD recording, and built-in DOOM launcher |
| **USB-C 3.0 SSD Recording** | `usb-ssd-standalone/` | 100% RAM-only | Standalone hibernation-safe USB-C 3.0 SSD recorder & probe |
| **Native DOOM on FX3** | `doom/` | RAM-only or via `opengated` | Native ARM64 DOOM with hardware audio & camera controls *(bring your own `DOOM1.WAD` — not included)* |
| **Exposure & WB Overlays** | `exposure-wb-overlays/` | LUTs + OSD tools | False-color / exposure / white-balance monitoring LUTs and OSD scope tools |
| **Fuji Film Simulation LUTs** | `fuji-luts/` | `.cube` LUTs | S-Log3 → Classic Chrome / Eterna / Provia / Velvia / Acros `.cube` generator and LUT pack |

> **Target & Safety**: Built and tested specifically for **Sony ILME-FX3 Firmware Ver. 7.02**. Every USB launcher enforces model/firmware verification and 15/15 USB safety refusals before sending any payload. RAM-only modules touch zero internal flash (reboot to revert completely). The permanent suite includes a one-click uninstaller (`permanent-suite/uninstall_permanent.command`). No Sony firmware files or copyrighted WAD files are included in this repository.

## Quick Start (macOS)

1. Double-click **`SETUP_MAC.command`** in the repository root.
   - Creates a local `.venv`, installs `pyusb`, `libusb-package`, `pycryptodomex`, and runs all 4 offline module self-tests (no camera required).
2. Connect your FX3 (Ver. 7.02) over USB-C in **USB Mass Storage** mode and run the module you want:
   - **Internal 4.2K RAW (RAM-only)**:
     1. Prep your Slot-2 exFAT CFexpress card once with `internal-raw/prep_exfat_pool.command`.
     2. Run `internal-raw/run_raw_rec.command`, unplug into Movie mode, wait ~3s, short-tap **Trash** (standalone RAW) or press **Red REC** with Slot-1 SD selected (dual-slot auto-sync).
     3. Unpack clips to `~/Desktop/FX3_RAW_Exports/` with `internal-raw/extract_pool_dng.command`.
   - **Permanent Suite** (Open Gate + 3:2 Playback + Scopes + USB-C SSD + DOOM + Boot Splash):
     - Install: `permanent-suite/install_permanent.command`
     - Status: `permanent-suite/check_status.command`
     - Custom boot logo: `permanent-suite/set_boot_logo.command`
     - Uninstall: `permanent-suite/uninstall_permanent.command`
   - **Standalone USB-C SSD**: `usb-ssd-standalone/record_usb_ssd.command`
   - **Standalone DOOM**: Place shareware `DOOM1.WAD` + `DOOM_FX3` on your SD card root and run `doom/play_doom_usb.command` (or launch directly from `opengated`).

## Rebuilding C Payloads From Source

Prebuilt, SHA-256-pinned ARM64 payloads are included. To cross-compile from C source on macOS/Linux:

```bash
.venv/bin/pip install ziglang
.venv/bin/python internal-raw/build_raw_rec.py
.venv/bin/python usb-ssd-standalone/build_usb_ssd_mount.py
.venv/bin/python doom/build_fx3_doom.py
```

To rebuild `permanent-suite/` from source, extract your own official Sony FX3 Ver. 7.02 `BODYDATA.DAT` and point `FX3_FW_ROOT` to the unpacked `nflasha15` root:

```bash
FX3_FW_ROOT=/path/to/nflasha15_unpacked .venv/bin/python permanent-suite/build_deploy.py
```

## Credits & Upstream Projects

- USB transport & Open Gate foundation: [ArcaneLantern/fx3-open-gate-test](https://github.com/ArcaneLantern/fx3-open-gate-test)
- Sony PMCA protocol layer: [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)
- DOOM engine: [ozkl/doomgeneric](https://github.com/ozkl/doomgeneric) (GPL-2.0)
