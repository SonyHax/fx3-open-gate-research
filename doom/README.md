# DOOM on Sony ILME-FX3 (Ver. 7.02)

Zero-flash, RAM-only port of [ozkl/doomgeneric](https://github.com/ozkl/doomgeneric) running natively on the Sony FX3's quad-core AArch64 Cortex-A35 Linux AP.

- **Display:** 320×200 DOOM integer 2×-scaled to **640×400** centered inside the FX3's live **640×480 RGBA4444** GRM OSD double buffers (cached `/dev/mem` + ARM64 `dc cvac` painter thread at ~200 Hz). Top/bottom 40px matte bars display live FPS, exit-hold progress, and button legend.
- **Input:** Reads FX3 7.02 hardware key states directly from `im.elf`'s `InfraInput` table (`libObj.so + 0x2cde48`) and temporarily zeroes only `appFw.so`'s UI subscriber callback/OSAL queue (`[node+0x30]`, `[node+0x38]`) so pressing REC or MENU never triggers Sony camera actions while playing.
- **Safety:** Zero writes to `/usr` or `/setting` flash. Power switch (`sub#0`, `kc=0x1`) stays 100% active. Clean restore on exit, hold-DELETE, `MENU+DELETE`, power-off, or fatal signal.

Visual preview rendered headlessly from real `DOOM1.WAD` through our exact FX3 RGBA4444 scaler: `preview_fx3_doom.png`.

## How to Play (USB RAM-Only Launch — Zero Flash Writes)

1. Copy **both files** from `SD_CARD_COPY/` onto the **root** of your FX3 SD card (or CFexpress card):
   - `DOOM_FX3` (462 KB stripped AArch64 binary)
   - `DOOM1.WAD` (4.2 MB id Software 1995 Shareware v1.9 — SHA-1 `5b2e249b9c5133ec987b3ea77596381dc0d6bc1d`; also auto-detects `DOOM.WAD` or `DOOM2.WAD` if you drop your own WAD!)
2. Put the card in your FX3, power on, set **USB Connection = Mass Storage**, and connect USB to your Mac.
3. Double-click **`play_doom_usb.command`** and press Enter.
   - Wait ~3 seconds for `OUTCOME: DOOM_ARMED`.
4. **Unplug the USB cable.** As soon as the FX3 remounts your SD card (~2 seconds), DOOM boots straight onto the flip-out LCD.

## Controls on the Sony FX3 Body

| FX3 Button | Hex Keycode | DOOM Action |
| :--- | :--- | :--- |
| **Control Wheel / D-Pad** (`▲ ▼ ◄ ►`) | `0x0003 / 0x0030 / 0x0015 / 0x01af` | Move Forward / Back, Turn Left / Right |
| **Zoom Rocker (W / T)** | `0x01f3 / 0x01f5` | Strafe Left / Strafe Right |
| **REC** or **Shutter** | `0x01f0 / 0x00a7` | **Fire** |
| **Center** or **Fn** or **AF-ON** | `0x01ac / 0x7095 / 0x0f000004` | **Use / Open Door** (Center also selects menu items) |
| **MENU** | `0x01ab` | DOOM Menu / Escape |
| **C1** | `0x0066` | Cycle Weapons (`1`–`7`) |
| **C2** | `0x70e7` | Automap (`TAB`) |
| **C3** or **C5** | `0x70ec / 0x7049` | Run (`SHIFT`) |
| **PLAY (`>`)** | `0x01f7` | `Y` (confirm Quit Game in menu) |
| **Hold DELETE (Trash) 1.5s** or **MENU + DELETE** | `0x01f8` | **Exit DOOM cleanly back to FX3 camera** |

## Rebuild & Offline Verification

```bash
"../.venv/bin/python" build_fx3_doom.py
```

Runs:
1. Native macOS headless test against `DOOM1.WAD` (115 frames → `preview_fx3_doom.png`)
2. AArch64 cross-compile (`DOOM_FX3`, GLIBC `<= 2.17` verified)
3. Freestanding CT6 launcher cross-compile (`libJit_fx3_doom.so`, 5,896 B `<= 65,520 B`)
4. Simulated CT6 USB launch + 15/15 safety refusal checks (`run_doom.py --selftest`)

> **Audio note:** This v1 build runs silent video + controls. Sound effects via FX3 speaker / 3.5mm jack will be a Phase 2 probe once we verify whether `/dev/snd/pcm*` is wired on the AP or routed through CP ADF.
