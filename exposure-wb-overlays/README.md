# Sony FX3 (7.02) & FX6 (6.02) — Custom Exposure & White Balance Overlays

All three tracks are complete, tested, cross-compiled for Cortex-A35 AArch64, and visually verified. **Zero flash writes.**

---

## Track A — 6 Hardware 33×33×33 `.cube` Monitor LUTs (`luts/`) — Ready for SD Card Today
Copy any `.cube` file to `/PRIVATE/SONY/PRO/LUT/` on your SD card and load it in Sony's **Manage User LUTs** (Display-only, 60 fps hardware, 0% CPU, never baked into XAVC recording):

| File | Purpose |
| :--- | :--- |
| `luts/SLOG3_EL_ZONE_FC.cube` | **S-Log3 EL Zone False Color** — stop-centered (`±0.5 EV`) around 18% middle grey (`41.05%` IRE = green, `+1 EV` skin = pink, `+2` yellow, `+3` orange, `+4/+5` red, `-1` cyan, `-2/-3` blue, `-4/-5` purple). |
| `luts/SLOG3_ARRI_IRE_FC.cube` | **S-Log3 → Rec.709 ARRI/SmallHD IRE False Color** — clean monochrome midtones with green `38–44%`, pink `52–58%`, yellow `92%+`, red clip, blue/purple shadows. |
| `luts/SLOG3_WB_NEUTRAL_CHECK.cube` | **S-Log3 White Balance Optical Magnifier** — smooth, banding-free 5.5× WB cast amplifier: aim at a grey card or white wall; warm glows **red/orange**, cool glows **blue**, green LED glows **neon green**, magenta glows **hot magenta** — dial Kelvin & G/M until the card turns **pure clean grey**! |
| `luts/SLOG3_WB_SKINTONE_CHECK.cube` | **S-Log3 Skin-Tone Hue & Exposure Check** — isolates skin on the Vectorscope `I`-line (`116–132°`), flagging green-shifted (lime) or magenta-shifted (hot pink) casts immediately. |
| `luts/REC709_EL_ZONE_FC.cube` | **Rec.709 / S-Cinetone EL Zone False Color**. |
| `luts/REC709_WB_NEUTRAL_CHECK.cube` | **Rec.709 / S-Cinetone White Balance Optical Magnifier**. |

Visual contact sheet: `luts/preview_contact_sheet.png` · Generator + automated tests: `luts/generate_luts.py`.

---

## Track B — Real-Time Custom OSD Scopes & Exposure/WB Engine (`scopes_osd/`)
Zero-dependency C99 engine rendering directly into Sony's `640×480` RGBA4444 GRM OSD framebuffer (`0.19 ms/frame` host, `~1.0 ms/frame` est. Cortex-A35 = `< 2%` CPU at 20 fps):

- **Overlays implemented in `scopes_osd/og_scopes.c` + `scopes_osd/og_scopes.h`:**
  1. **Luma Waveform (`OG_SCOPE_WAVEFORM`)** — phosphor accumulation + S-Log3 41% grey & 100% clip graticules.
  2. **RGB Parade (`OG_SCOPE_PARADE`)** — R/G/B waveforms side-by-side for instant WB balance across tonal zones.
  3. **Vectorscope (`OG_SCOPE_VECTORSCOPE`)** — Rec.709 75% target boxes, amber **Skin-Tone `I`-Line (`123°`)**, automatic `2.4×` zoom in S-Log3 mode.
  4. **EL Zone False Color (`OG_SCOPE_FALSE_COLOR`)** — semi-transparent stop overlay + labeled left-edge stop legend.
  5. **Spot Exposure + Grey-Card WB Telemetry Pill (`OG_SCOPE_SPOT_HUD`)** — center reticle computing live **`IRE %`**, **`±EV` stops**, **`ΔK`** warm/cool bar, **`ΔG/M`** green/magenta tint bar, and emerald **`WB LOCKED NEUTRAL`** indicator.
- **Visual previews (pixel-exact `640×480` RGBA4444 composited):**
  - `scopes_osd/preview_scopes_hud.png`
  - `scopes_osd/preview_false_color_hud.png`
- **Cortex-A35 AArch64 cross-compiled artifacts (zero warnings `-Wall -Wextra -Werror`):**
  - `scopes_osd/build_aarch64_og_scopes.o` — ready to link directly into `opengated`!
  - `scopes_osd/build_aarch64_probe_yuv_dmm` (`20 KB`, **100% read-only**) — run once on a live FX3 in Movie Standby to log the exact live-view YUV DMM key (top shared `DmmCfg.bin` candidates: `0x551` `640×480` YUV422, `0x3f6`/`0x689`/`0x647` `3.24 MB`).
- **Zero-flicker OSD hook exports verified on BOTH cameras:** `GRM_fbrmRegisterDrawCompletionCb` & `GRM_fbrmLockSwap` (`FX3 libObj.so + 0xf3884 / +0xf3820`; `FX6 libgrm.so + 0x23794 / +0x23730`).

---

## Track C — Hidden Hardware `VSM` Binary Trace (`vsm_re/VSM_REPORT.md`)
- Proved with full Thumb-2 disassembly that while Sony left `VDF::VdfSrvcCmdSetVsm` (`0x5f8214`, opcode `0x2001:0xF00F`) compiled into FX3 `7.02`, the **device-layer `0xF00F` receiver (`FX6 0x61c0a6`) and `cpActVSMWidgetService` were stripped from FX3 `7.02` at compile time**.
- Full hardware `PQD_Histogram_YDET`, `DevCmdSetMonitorLut`, and `DevCmdUpdateYuvPin` remain 100% live on both FX3 and FX6 — confirming **Track A (33³ LUTs) + Track B (`og_scopes.c` via live-view YUV DMM)** is the single cleanest architecture for both bodies.

---

## Morning Follow-Up Steps
1. **Try the LUTs immediately (zero code):** copy `luts/*.cube` to `/PRIVATE/SONY/PRO/LUT/` on an SD card and test EL Zone + WB Neutral Check on your FX3 or FX6.
2. **Lock onto the live-view YUV DMM pool (5 seconds, 100% read-only):** run `scopes_osd/build_aarch64_probe_yuv_dmm` on your personal FX3 in Movie Standby and bring back `/av/probe_yuv_dmm.log` — then we wire `og_scopes.o` straight into `opengated` with the `GRM_fbrmRegisterDrawCompletionCb` zero-flicker hook!
