# Sony FX3 — Fuji & Film Simulation 33³ `.cube` LUT Pack

16 Sony FX3-ready **33×33×33 `.cube` User LUTs** targeting **S-Log3 / S-Gamut3.Cine** (fills all 16 FX3 User LUT slots). Built from the clean-room film simulation recipes and cinema shoulder math in [ivica00/bionz-x-research](https://github.com/ivica00/bionz-x-research).

## Included LUTs (`luts/`)

| # | File | Look | Notes |
| ---: | :--- | :--- | :--- |
| 01 | `Fuji_ClassicChrome_SL3.cube` | Fuji Classic Chrome | Documentary contrast, muted skies/foliage, protected skin |
| 02 | `Fuji_ClassicNeg_SL3.cube` | Fuji Classic Neg | Teal-leaning shadows, warm highlights, punchy contrast |
| 03 | `Fuji_NostalgicNeg_SL3.cube` | Fuji Nostalgic Neg | Amber highlights, lifted blacks, vintage warmth |
| 04 | `Fuji_RealaAce_SL3.cube` | Fuji Reala Ace | Faithful neutral color with crisp modern contrast |
| 05 | `Fuji_Eterna_SL3.cube` | Fuji ETERNA | Cinema low-contrast, soft lifted blacks, gentle saturation |
| 06 | `Fuji_EternaBleach_SL3.cube` | Fuji Eterna Bleach Bypass | Desaturated silver-retention look, strong contrast |
| 07 | `Fuji_ProNegStd_SL3.cube` | Fuji PRO Neg. Std | Soft portrait gradation, gentle shadow roll-in |
| 08 | `Fuji_ProNegHi_SL3.cube` | Fuji PRO Neg. Hi | Punchier studio portrait negative |
| 09 | `Fuji_Astia_SL3.cube` | Fuji Astia | Soft-contrast vibrant slide film |
| 10 | `Fuji_Velvia_SL3.cube` | Fuji Velvia | High-contrast saturated landscape slide film |
| 11 | `Fuji_Acros_SL3.cube` | Fuji Acros | Tonal monochrome with deep shadows |
| 12 | `Kodak_Portra400_SL3.cube` | Kodak Portra 400 | Warm highlights, smooth skin tones, soft shoulder |
| 13 | `Kodak_Gold200_SL3.cube` | Kodak Gold 200 | Golden midtones, punchy nostalgic color |
| 14 | `Kodak_Vision3_800T_SL3.cube` | Kodak Vision3 800T | Cool tungsten shadows, warm halation-style highlights |
| 15 | `Fuji_Provia709_SL3.cube` | Fuji PROVIA Rec.709 | Clean neutral cinema Rec.709 baseline (for A/B) |
| 16 | `ARRI_Classic709_SL3.cube` | ARRI Classic Rec.709 | S-Log3 → LogC3/AWG3 → Classic Rec.709 rendering |

Visual preview of all 16 LUTs on a synthetic S-Log3 / S-Gamut3.Cine test chart: `preview_contact_sheet.png`.

## Install on Sony FX3 (Ver. 2.00 – 7.02)

1. **Copy to card:**
   - **SD card:** copy the `PRIVATE` folder inside `SD_CARD_COPY/` to the root of your SD card (so LUTs sit in `/PRIVATE/SONY/PRO/LUT/`).
   - **CFexpress Type A card:** copy the `SONY` folder inside `CFEXPRESS_COPY/` to the root of your CFexpress card (so LUTs sit in `/SONY/PRO/LUT/`).
2. **Import into FX3:**
   - `MENU` → **Exposure/Color** → **Color/Tone** → **Manage User LUTs** → **Import/Edit** → pick `User1`–`User16` → select `.cube` from card.
3. **Use while shooting (works with Open Gate):**
   - **Monitor only (keep recording S-Log3):** `MENU` → **Shooting** → **Image Quality/Rec** → **Log Shooting Setting** → `Flexible ISO` or `Cine EI`, set **Select LUT** to your imported Fuji LUT, and turn **Display LUT** `On` (and optionally **Embed LUT File** `On`).
   - **Bake look directly into recorded video (Fuji-style SOOC):** turn **Log Shooting** `Off`, go to **Picture Profile** → select **`PPLUT1`–`PPLUT4`** → set **Select LUT** to your imported Fuji LUT.

## Regenerating / Customizing (`generate_fx3_luts.py`)

```bash
# Default pack (S-Log3 / S-Gamut3.Cine, 0 EV, 33-point)
/opt/homebrew/bin/python3.11 generate_fx3_luts.py

# Compensate for +1 EV ETTR exposure (rated at -1 EV in LUT)
/opt/homebrew/bin/python3.11 generate_fx3_luts.py --ev -1.0 --out ./luts_ettr_minus1ev

# Target PP9 (S-Gamut3 instead of S-Gamut3.Cine)
/opt/homebrew/bin/python3.11 generate_fx3_luts.py --gamut S-Gamut3 --out ./luts_sgamut3

# Bridge an official Fujifilm F-Log / F-Log2 / F-Log2 C .cube onto FX3 S-Log3
/opt/homebrew/bin/python3.11 generate_fx3_luts.py --bridge /path/to/official_fuji.cube
```
