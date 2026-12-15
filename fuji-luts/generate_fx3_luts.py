#!/usr/bin/env python3
"""Generate Sony FX3 S-Log3 / S-Gamut3.Cine 33^3 .cube LUTs from bionz-x-research film recipes.

Color science & recipes ported directly from ivica00/bionz-x-research:
  - Sony S-Log3 / S-Gamut3.Cine decoding (lut_core/color.py)
  - Scene-referred cinema shoulder & highlight compression (lut_core/arri.py)
  - 3D nonlinear film simulation recipes (mods/film_sims/film_recipes_3d.py)
  - Fujifilm F-Log / F-Log2 / F-Log2 C -> Sony S-Log3 bridge (lut_core/aces_fuji.py)

Usage:
  python3 generate_fx3_luts.py                        # Generate all 16 FX3 33^3 .cube LUTs + preview PNG
  python3 generate_fx3_luts.py --ev -1.0              # Generate -1 EV compensated pack (for +1 EV ETTR shooters)
  python3 generate_fx3_luts.py --gamut S-Gamut3       # Target PP9 (S-Gamut3) instead of S-Gamut3.Cine
  python3 generate_fx3_luts.py --bridge fuji.cube     # Re-base an official Fujifilm F-Log/F-Log2/F-Log2C .cube onto FX3 S-Log3
"""
from __future__ import annotations

import argparse
import math
import shutil
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import numpy as np


# ---------------------------------------------------------------------------
# Color primaries & Sony S-Log3 / Fujifilm F-Log curves (bionz-x-research)
# ---------------------------------------------------------------------------

D65 = (0.3127, 0.3290)
PRIMARIES = {
    "AWG3":          ((0.6840, 0.3130), (0.2210, 0.8480), (0.0861, -0.1020)),
    "Rec.709":       ((0.6400, 0.3300), (0.3000, 0.6000), (0.1500,  0.0600)),
    "Rec.2020":      ((0.7080, 0.2920), (0.1700, 0.7970), (0.1310,  0.0460)),
    "F-Gamut C":     ((0.7347, 0.2653), (0.0263, 0.9737), (0.1173, -0.0224)),
    "S-Gamut3.Cine": ((0.7660, 0.2750), (0.2250, 0.8000), (0.0890, -0.0870)),
    "S-Gamut3":      ((0.7300, 0.2800), (0.1400, 0.8550), (0.1000, -0.0500)),
}

# Verified D65 SMPTE RP 177 S-Gamut3.Cine -> F-Gamut C matrix (bionz-x-research aces_fuji.py)
SGAMUT3CINE_TO_FGAMUTC = np.array([
    [ 0.76441849,  0.29251440, -0.05693289],
    [-0.00482838,  1.07961451, -0.07478613],
    [-0.02944366, -0.02539662,  1.05484029],
], dtype=np.float64)

FLOG_CURVE = {
    "a": 0.555556, "b": 0.009468, "c": 0.344676, "d": 0.790453,
    "e": 8.735631, "f": 0.092864, "cut1": 0.00089, "cut2": 0.100537775223865,
}
FLOG2_CURVE = {
    "a": 5.555556, "b": 0.064829, "c": 0.245281, "d": 0.384316,
    "e": 8.799461, "f": 0.092864, "cut1": 0.000889, "cut2": 0.100686685370811,
}


def rgb_to_xyz_matrix(name: str) -> np.ndarray:
    p = np.array([[x / y, 1.0, (1.0 - x - y) / y] for x, y in PRIMARIES[name]], dtype=np.float64).T
    w = np.array([D65[0] / D65[1], 1.0, (1.0 - D65[0] - D65[1]) / D65[1]], dtype=np.float64)
    s = np.linalg.solve(p, w)
    return p * s[None, :]


def gamut_matrix(src: str, dst: str) -> np.ndarray:
    if src == dst:
        return np.eye(3, dtype=np.float64)
    if src == "S-Gamut3.Cine" and dst == "F-Gamut C":
        return SGAMUT3CINE_TO_FGAMUTC.copy()
    if src == "S-Gamut3" and dst == "F-Gamut C":
        m_s3_to_cine = np.linalg.solve(rgb_to_xyz_matrix("S-Gamut3.Cine"), rgb_to_xyz_matrix("S-Gamut3"))
        return SGAMUT3CINE_TO_FGAMUTC @ m_s3_to_cine
    return np.linalg.solve(rgb_to_xyz_matrix(dst), rgb_to_xyz_matrix(src))


def slog3_encode(x: np.ndarray) -> np.ndarray:
    x = np.asarray(x, dtype=np.float64)
    hi = (420.0 + np.log10(np.maximum(x + 0.01, 1e-12) / 0.19) * 261.5) / 1023.0
    lo = (x * (171.2102946929 - 95.0) / 0.01125 + 95.0) / 1023.0
    return np.where(x >= 0.01125, hi, lo)


def slog3_decode(y: np.ndarray) -> np.ndarray:
    y = np.asarray(y, dtype=np.float64)
    hi = np.power(10.0, (y * 1023.0 - 420.0) / 261.5) * 0.19 - 0.01
    lo = (y * 1023.0 - 95.0) * 0.01125 / (171.2102946929 - 95.0)
    return np.where(y >= 171.2102946929 / 1023.0, hi, lo)


def flog_encode(linear: np.ndarray, curve: dict[str, float]) -> np.ndarray:
    x = np.asarray(linear, dtype=np.float64)
    hi = curve["c"] * np.log10(np.maximum(curve["a"] * x + curve["b"], 1e-12)) + curve["d"]
    lo = curve["e"] * x + curve["f"]
    return np.where(x >= curve["cut1"], hi, lo)


# ---------------------------------------------------------------------------
# Scene-referred S-Log3 -> Rec.709 cinema base (smooth zero floor, gamut-safe)
# ---------------------------------------------------------------------------

_SHOULDER_SCENE = np.geomspace(1e-5, 64.0, 24)
_SHOULDER_CODE_RAW = np.array([
    0.0148, 0.0148, 0.0149, 0.0149, 0.0151, 0.0155, 0.0164, 0.0182,
    0.0216, 0.0285, 0.0452, 0.0813, 0.1374, 0.2228, 0.3457, 0.4832,
    0.6190, 0.7531, 0.8705, 0.9406, 0.9778, 0.9940, 0.9993, 1.0000,
], dtype=np.float64)
# Subtract the 0.0148 floor and re-normalize so black (0.0) maps smoothly to 0.0 without a step jump.
_SHOULDER_CODE = (_SHOULDER_CODE_RAW - _SHOULDER_CODE_RAW[0]) / (1.0 - _SHOULDER_CODE_RAW[0])

_LOGC3_CUT, _LOGC3_A, _LOGC3_B, _LOGC3_C, _LOGC3_D, _LOGC3_E, _LOGC3_F = (
    0.010591, 5.555556, 0.052272, 0.247190, 0.385537, 5.367655, 0.092809
)


def _soft_gamut_map_rec709(lin709: np.ndarray) -> np.ndarray:
    """Luminance-preserving gamut compression for negative channels from wide-gamut S-Gamut3.Cine."""
    y = 0.2126 * lin709[..., 0] + 0.7152 * lin709[..., 1] + 0.0722 * lin709[..., 2]
    y_pos = np.maximum(y, 0.0)
    mn = np.min(lin709, axis=-1)
    # When mn < 0 and y_pos > 0, desaturate toward (y_pos, y_pos, y_pos) just enough to keep min == 0
    denom = np.maximum(y_pos - mn, 1e-12)
    scale = np.where((mn < 0.0) & (y_pos > 0.0), y_pos / denom, 1.0)
    mapped = y_pos[..., None] + scale[..., None] * (lin709 - y_pos[..., None])
    return np.maximum(mapped, 0.0)


def _cinema_shoulder(linear: np.ndarray) -> np.ndarray:
    linear = np.asarray(linear, dtype=np.float64)
    curved = np.interp(
        np.log10(np.maximum(linear, 1e-5)),
        np.log10(_SHOULDER_SCENE),
        _SHOULDER_CODE,
        left=0.0,
        right=1.0,
    )
    return np.where(linear <= 0.0, 0.0, curved)


def _compress_highlights(rgb: np.ndarray, start: float = 0.45, amount: float = 0.65) -> np.ndarray:
    """Organic film-like highlight desaturation toward peak as bright channels enter the shoulder."""
    peak = np.max(rgb, axis=-1, keepdims=True)
    span = max(1e-6, 1.0 - start)
    weight = np.clip((peak - start) / span, 0.0, 1.0) ** 2
    scale = 1.0 - amount * weight
    return np.clip(peak - (peak - rgb) * scale, 0.0, 1.0)


def slog3_to_base_rec709(
    slog3_codes: np.ndarray,
    gamut: str = "S-Gamut3.Cine",
    ev_shift: float = 0.0,
) -> np.ndarray:
    """Convert full-range Sony S-Log3 codes [0, 1] -> clean cinema Rec.709 display RGB [0, 1]."""
    lin_src = slog3_decode(np.clip(slog3_codes, 0.0, 1.0))
    if abs(ev_shift) > 1e-9:
        lin_src = lin_src * (2.0 ** ev_shift)
    m_to_709 = gamut_matrix(gamut, "Rec.709")
    lin709 = _soft_gamut_map_rec709(lin_src @ m_to_709.T)
    display = _cinema_shoulder(lin709)
    return _compress_highlights(np.clip(display, 0.0, 1.0), start=0.50, amount=0.55)


def slog3_to_arri_classic709(
    slog3_codes: np.ndarray,
    gamut: str = "S-Gamut3.Cine",
    ev_shift: float = 0.0,
) -> np.ndarray:
    """Exact bionz-x-research arri.py S-Log3 -> AWG3/LogC3 -> Classic Rec.709 rendering."""
    lin_src = slog3_decode(np.clip(slog3_codes, 0.0, 1.0))
    if abs(ev_shift) > 1e-9:
        lin_src = lin_src * (2.0 ** ev_shift)
    m_to_awg = gamut_matrix(gamut, "AWG3")
    awg = lin_src @ m_to_awg.T
    logc = np.where(
        awg > _LOGC3_CUT,
        _LOGC3_C * np.log10(np.maximum(_LOGC3_A * awg + _LOGC3_B, 1e-12)) + _LOGC3_D,
        _LOGC3_E * awg + _LOGC3_F,
    )
    logc = np.clip(logc, 0.0, 1.0)
    awg_dec = np.where(
        logc > _LOGC3_E * _LOGC3_CUT + _LOGC3_F,
        (10.0 ** ((logc - _LOGC3_D) / _LOGC3_C) - _LOGC3_B) / _LOGC3_A,
        (logc - _LOGC3_F) / _LOGC3_E,
    )
    m_awg_to_709 = gamut_matrix("AWG3", "Rec.709")
    lin709 = _soft_gamut_map_rec709(awg_dec @ m_awg_to_709.T)
    display = _cinema_shoulder(lin709)
    return _compress_highlights(np.clip(display, 0.0, 1.0), start=0.45, amount=0.65)


# ---------------------------------------------------------------------------
# FilmRecipe3D & evaluate_recipe_3d (exact port from bionz-x-research)
# ---------------------------------------------------------------------------

@dataclass(frozen=True)
class FilmRecipe3D:
    name: str
    filename: str
    shadow_toe: float = 0.0
    mid_contrast: float = 1.0
    crossover: float = 0.28
    highlight_rolloff: float = 0.0
    shoulder: float = 0.0
    black_fade: float = 0.0
    white_ceiling: float = 1.0
    saturation: float = 1.0
    warmth: float = 0.0
    red_amber: float = 0.0
    green_olive: float = 0.0
    blue_cyan: float = 0.0
    highlight_desat: float = 0.0
    shadow_desat: float = 0.0
    sky_luma: float = 0.0
    sky_sat: float = 0.0
    foliage_luma: float = 0.0
    foliage_sat: float = 0.0
    red_luma: float = 0.0
    red_sat: float = 0.0
    red_highlight_hue: float = 0.0
    yellow_hue: float = 0.0
    skin_protect: float = 0.65
    shadow_warmth: float = 0.0
    shadow_tint: float = 0.0
    highlight_warmth: float = 0.0
    highlight_tint: float = 0.0
    monochrome: bool = False
    bw_weights: tuple[float, float, float] = (0.30, 0.59, 0.11)
    sepia: bool = False


# Exact 15 recipe LUTs + 1 ARRI Classic 709 = 16 LUTs (fills all 16 Sony FX3 User LUT slots)
FX3_RECIPES: list[FilmRecipe3D] = [
    FilmRecipe3D(
        name="Fuji Classic Chrome",
        filename="Fuji_ClassicChrome_SL3.cube",
        shadow_toe=-0.233, mid_contrast=1.191, crossover=0.273,
        highlight_rolloff=0.345, shoulder=0.145, white_ceiling=0.9762,
        saturation=0.8705, warmth=0.0011, red_amber=0.055, green_olive=0.0745,
        blue_cyan=0.1845, highlight_desat=0.412, sky_luma=-0.0095, sky_sat=0.011,
        foliage_luma=0.0075, foliage_sat=-0.0495, red_luma=0.0125,
        red_highlight_hue=0.268, skin_protect=0.82,
        shadow_warmth=0.0009, shadow_tint=0.0014, highlight_warmth=0.0023,
    ),
    FilmRecipe3D(
        name="Fuji Classic Neg",
        filename="Fuji_ClassicNeg_SL3.cube",
        shadow_toe=-0.3505, mid_contrast=1.0945, crossover=0.30,
        highlight_rolloff=0.673, shoulder=0.3545, saturation=0.9255,
        warmth=0.0139, red_amber=0.1075, green_olive=0.2895, blue_cyan=0.2625,
        highlight_desat=0.221, shadow_desat=0.0775, sky_luma=0.10, sky_sat=-0.027,
        foliage_luma=0.0495, foliage_sat=-0.0005, red_luma=0.007, red_sat=0.0775,
        red_highlight_hue=0.362, yellow_hue=-0.0775, skin_protect=0.65,
        shadow_warmth=-0.0059, shadow_tint=-0.025,
        highlight_warmth=0.0176, highlight_tint=0.0144,
    ),
    FilmRecipe3D(
        name="Fuji Nostalgic Neg",
        filename="Fuji_NostalgicNeg_SL3.cube",
        shadow_toe=-0.06, mid_contrast=1.08, crossover=0.24,
        highlight_rolloff=0.42, black_fade=0.010, white_ceiling=0.985,
        saturation=0.94, warmth=0.048, red_amber=0.18, green_olive=0.10,
        blue_cyan=0.15, highlight_desat=0.30, sky_luma=-0.10, sky_sat=-0.12,
        foliage_luma=-0.02, foliage_sat=-0.10, red_luma=0.04,
        red_highlight_hue=0.14, skin_protect=0.75,
        highlight_warmth=0.048, highlight_tint=0.025,
    ),
    FilmRecipe3D(
        name="Fuji Reala Ace",
        filename="Fuji_RealaAce_SL3.cube",
        shadow_toe=-0.053, mid_contrast=1.111, crossover=0.455,
        highlight_rolloff=0.175, shoulder=0.175, saturation=0.965,
        warmth=0.0021, red_amber=0.087, green_olive=0.02, blue_cyan=0.041,
        sky_luma=-0.064, sky_sat=-0.095, foliage_luma=0.004, foliage_sat=-0.22,
        red_luma=-0.0245, red_highlight_hue=0.064, skin_protect=0.62,
        shadow_warmth=0.0028, shadow_tint=0.001,
        highlight_warmth=0.0024, highlight_tint=0.0024,
    ),
    FilmRecipe3D(
        name="Fuji ETERNA",
        filename="Fuji_Eterna_SL3.cube",
        shadow_toe=0.087, mid_contrast=0.935, crossover=0.265,
        highlight_rolloff=0.033, black_fade=0.0234, white_ceiling=0.9766,
        saturation=0.8075, warmth=0.0008, red_amber=0.0815, green_olive=0.046,
        blue_cyan=0.064, highlight_desat=0.115, sky_luma=0.008, sky_sat=-0.074,
        foliage_luma=0.012, foliage_sat=-0.0595, red_luma=0.0015,
        red_highlight_hue=0.175, skin_protect=0.62,
        shadow_tint=-0.0006, highlight_warmth=0.0016, highlight_tint=-0.0016,
    ),
    FilmRecipe3D(
        name="Fuji Eterna Bleach Bypass",
        filename="Fuji_EternaBleach_SL3.cube",
        shadow_toe=-0.0615, mid_contrast=1.0785, crossover=0.455,
        highlight_rolloff=0.237, shoulder=0.157, saturation=0.6985,
        warmth=-0.0037, red_amber=0.2415, green_olive=0.1085, blue_cyan=0.3015,
        highlight_desat=0.233, shadow_desat=0.0775, sky_luma=0.048, sky_sat=-0.273,
        foliage_luma=-0.0135, foliage_sat=-0.1915, red_luma=0.018, red_sat=-0.07,
        red_highlight_hue=0.311, yellow_hue=-0.0775, skin_protect=0.356,
        shadow_warmth=-0.0026, shadow_tint=-0.0014,
        highlight_warmth=0.0031, highlight_tint=-0.0049,
    ),
    FilmRecipe3D(
        name="Fuji PRO Neg Std",
        filename="Fuji_ProNegStd_SL3.cube",
        shadow_toe=0.0745, mid_contrast=0.951, crossover=0.269,
        highlight_rolloff=0.131, shoulder=0.095, black_fade=0.0105,
        white_ceiling=0.9753, saturation=0.855, warmth=-0.0024, red_amber=0.099,
        green_olive=-0.0285, blue_cyan=0.027, sky_luma=0.0095, sky_sat=-0.071,
        foliage_luma=-0.005, foliage_sat=-0.034, red_luma=0.0245,
        red_highlight_hue=-0.25, skin_protect=0.398,
        shadow_warmth=-0.0045, shadow_tint=-0.0006,
        highlight_warmth=0.004, highlight_tint=0.0024,
    ),
    FilmRecipe3D(
        name="Fuji PRO Neg Hi",
        filename="Fuji_ProNegHi_SL3.cube",
        shadow_toe=-0.10, mid_contrast=1.14, crossover=0.28,
        highlight_rolloff=0.34, shoulder=0.30, black_fade=0.002,
        white_ceiling=0.996, saturation=0.95, warmth=0.008, red_amber=0.05,
        green_olive=0.04, blue_cyan=0.04, highlight_desat=0.20,
        sky_luma=-0.05, sky_sat=-0.04, skin_protect=0.92,
        shadow_warmth=0.004, highlight_warmth=0.012,
    ),
    FilmRecipe3D(
        name="Fuji Astia",
        filename="Fuji_Astia_SL3.cube",
        shadow_toe=-0.029, mid_contrast=1.095, crossover=0.3705,
        white_ceiling=0.9855, saturation=1.053, red_amber=0.103,
        green_olive=0.009, blue_cyan=-0.027, highlight_desat=0.185,
        sky_luma=-0.0135, sky_sat=0.065, foliage_luma=0.023, foliage_sat=-0.0955,
        red_luma=-0.014, red_highlight_hue=-0.165, skin_protect=0.68,
        shadow_warmth=0.001, shadow_tint=0.0004,
        highlight_warmth=0.0014, highlight_tint=0.003,
    ),
    FilmRecipe3D(
        name="Fuji Velvia",
        filename="Fuji_Velvia_SL3.cube",
        shadow_toe=-0.251, mid_contrast=1.2435, crossover=0.228,
        highlight_rolloff=0.025, white_ceiling=0.9735, saturation=1.1755,
        warmth=0.0006, red_amber=0.04, green_olive=-0.03, blue_cyan=-0.0635,
        sky_luma=-0.028, sky_sat=0.028, foliage_luma=-0.007, foliage_sat=0.029,
        red_luma=0.0045, red_highlight_hue=0.255, skin_protect=0.488,
        shadow_warmth=-0.0026, highlight_warmth=0.0014, highlight_tint=0.002,
    ),
    FilmRecipe3D(
        name="Fuji Acros",
        filename="Fuji_Acros_SL3.cube",
        shadow_toe=-0.1575, mid_contrast=1.0175, crossover=0.212,
        highlight_rolloff=0.13, shoulder=0.121, saturation=0.0,
        foliage_luma=0.014, red_luma=0.026, skin_protect=0.0,
        monochrome=True, bw_weights=(0.2145, 0.6755, 0.11),
    ),
    FilmRecipe3D(
        name="Kodak Portra 400",
        filename="Kodak_Portra400_SL3.cube",
        shadow_toe=0.05, mid_contrast=0.98, crossover=0.26,
        highlight_rolloff=0.52, shoulder=0.50, black_fade=0.006,
        white_ceiling=0.995, saturation=0.95, warmth=0.030, red_amber=0.08,
        green_olive=0.09, blue_cyan=0.07, highlight_desat=0.30,
        sky_luma=-0.03, sky_sat=-0.08, foliage_luma=0.02, foliage_sat=-0.10,
        red_luma=0.02, red_highlight_hue=0.05, skin_protect=0.92,
        shadow_warmth=0.010, highlight_warmth=0.025,
    ),
    FilmRecipe3D(
        name="Kodak Gold 200",
        filename="Kodak_Gold200_SL3.cube",
        shadow_toe=-0.06, mid_contrast=1.10, crossover=0.27,
        highlight_rolloff=0.36, shoulder=0.35, black_fade=0.006,
        white_ceiling=0.995, saturation=1.08, warmth=0.045, red_amber=0.14,
        green_olive=0.05, blue_cyan=0.08, highlight_desat=0.20,
        sky_luma=-0.07, sky_sat=-0.06, foliage_luma=0.04, foliage_sat=0.03,
        red_luma=0.04, red_highlight_hue=0.10, skin_protect=0.88,
        shadow_warmth=0.015, highlight_warmth=0.038,
    ),
    FilmRecipe3D(
        name="Kodak Vision3 800T",
        filename="Kodak_Vision3_800T_SL3.cube",
        shadow_toe=-0.12, mid_contrast=1.15, crossover=0.28,
        highlight_rolloff=0.52, shoulder=0.55, black_fade=0.012,
        white_ceiling=0.985, saturation=0.90, warmth=-0.055, red_amber=0.14,
        green_olive=0.08, blue_cyan=0.20, highlight_desat=0.32,
        sky_luma=-0.10, sky_sat=0.06, foliage_luma=-0.06, foliage_sat=-0.14,
        red_luma=0.03, red_highlight_hue=0.16, skin_protect=0.80,
        shadow_warmth=-0.045, shadow_tint=-0.010,
        highlight_warmth=0.045, highlight_tint=0.012,
    ),
    FilmRecipe3D(
        name="Fuji PROVIA Rec709",
        filename="Fuji_Provia709_SL3.cube",
    ),
]


def _shoulder_vec(y: np.ndarray, strength: float, knee: float = 0.55) -> np.ndarray:
    s = float(np.clip(strength, 0.0, 1.0))
    if s <= 1e-9:
        return y
    k = float(knee)
    u = np.clip((y - k) / max(1.0 - k, 1e-9), 0.0, 1.0)
    g = u + s * u * u * (1.0 - u)
    return np.where(y <= k, y, k + (1.0 - k) * g)


def _filmic_tone_vec(x: np.ndarray, r: FilmRecipe3D) -> np.ndarray:
    x = np.clip(x, 0.0, 1.0)
    xc = float(np.clip(r.crossover, 0.08, 0.80))
    m0 = float(np.clip(1.0 + 1.30 * r.shadow_toe, 0.35, 2.0))
    m1 = float(np.clip(r.mid_contrast, 0.50, 1.70))
    m2 = float(np.clip(1.0 - 0.85 * r.highlight_rolloff, 0.08, 1.0))
    yc = float(np.clip(xc * 0.5 * (m0 + m1), 0.02, 0.95))
    span = 1.0 - xc

    def hermite(t: np.ndarray, y1: float, slope1: float, y2: float, slope2: float, h: float) -> np.ndarray:
        h00 = 2.0 * t**3 - 3.0 * t**2 + 1.0
        h10 = t**3 - 2.0 * t**2 + t
        h01 = -2.0 * t**3 + 3.0 * t**2
        h11 = t**3 - t**2
        return h00 * y1 + h10 * h * slope1 + h01 * y2 + h11 * h * slope2

    t_shad = np.clip(x / max(xc, 1e-9), 0.0, 1.0)
    y_shad = hermite(t_shad, 0.0, m0, yc, m1, xc)
    t_hi = np.clip((x - xc) / max(span, 1e-9), 0.0, 1.0)
    y_hi = hermite(t_hi, yc, m1, 1.0, m2, span)
    y = np.where(x <= xc, y_shad, y_hi)
    y = _shoulder_vec(np.clip(y, 0.0, 1.0), r.shoulder)
    return np.clip(r.black_fade + (r.white_ceiling - r.black_fade) * np.clip(y, 0.0, 1.0), 0.0, 1.0)


def _hue_weight(hue_deg: np.ndarray, center_deg: float, half_width: float) -> np.ndarray:
    diff = np.abs(((hue_deg - center_deg + 180.0) % 360.0) - 180.0)
    u = np.clip(diff / half_width, 0.0, 1.0)
    return 0.5 * (1.0 + np.cos(np.pi * u))


def _look_matrix(r: FilmRecipe3D) -> np.ndarray:
    sat = r.saturation
    lr, lg, lb = 0.2126, 0.7152, 0.0722
    m_sat = np.array([
        [lr + (1.0 - lr) * sat, lg * (1.0 - sat), lb * (1.0 - sat)],
        [lr * (1.0 - sat), lg + (1.0 - lg) * sat, lb * (1.0 - sat)],
        [lr * (1.0 - sat), lg * (1.0 - sat), lb + (1.0 - lb) * sat],
    ], dtype=np.float64)
    ra = float(np.clip(r.red_amber, -0.35, 0.35))
    go = float(np.clip(r.green_olive, -0.35, 0.35))
    bc = float(np.clip(r.blue_cyan, -0.35, 0.35))
    m_hue = np.array([
        [1.0 - ra, ra, 0.0],
        [go * 0.5, 1.0 - go, go * 0.5],
        [0.0, bc, 1.0 - bc],
    ], dtype=np.float64)
    return m_hue @ m_sat


def evaluate_recipe_3d(rgb: np.ndarray, r: FilmRecipe3D) -> np.ndarray:
    rgb = np.clip(np.asarray(rgb, dtype=np.float64), 0.0, 1.0)
    if r.filename == "Fuji_Provia709_SL3.cube":
        return rgb

    toned = _filmic_tone_vec(rgb, r)
    luma = 0.2126 * toned[..., 0] + 0.7152 * toned[..., 1] + 0.0722 * toned[..., 2]
    cb = toned[..., 2] - luma
    cr = toned[..., 0] - luma
    chroma = np.hypot(cb, cr)
    sat_mask = np.clip(chroma / 0.12, 0.0, 1.0)
    hue_deg = (np.degrees(np.arctan2(cb, cr)) + 360.0) % 360.0

    skin_w = (
        r.skin_protect
        * _hue_weight(hue_deg, 350.0, 38.0)
        * np.clip(chroma / 0.06, 0.0, 1.0)
        * (1.0 - np.clip((chroma - 0.28) / 0.15, 0.0, 1.0))
    )
    w_sky = np.maximum(_hue_weight(hue_deg, 105.0, 48.0), _hue_weight(hue_deg, 155.0, 42.0)) * sat_mask
    w_foliage = _hue_weight(hue_deg, 225.0, 52.0) * sat_mask * (1.0 - skin_w)
    w_red = _hue_weight(hue_deg, 5.0, 40.0) * sat_mask

    if r.monochrome:
        wr, wg, wb = r.bw_weights
        mono = wr * toned[..., 0] + wg * toned[..., 1] + wb * toned[..., 2]
        dy = (r.sky_luma * w_sky + r.foliage_luma * w_foliage + r.red_luma * w_red) * np.clip(chroma / 0.10, 0.0, 1.0)
        mono = np.clip(mono + dy, 0.0, 1.0)
        if r.sepia:
            taper = np.clip(4.0 * mono * (1.0 - mono), 0.0, 1.0)
            return np.stack([
                np.clip(mono + 0.075 * taper, 0.0, 1.0),
                np.clip(mono + 0.018 * taper, 0.0, 1.0),
                np.clip(mono - 0.090 * taper, 0.0, 1.0),
            ], axis=-1)
        return np.repeat(mono[..., None], 3, axis=-1)

    mat = _look_matrix(r)
    out = np.clip(toned @ mat.T, 0.0, 1.0)

    y_out = 0.2126 * out[..., 0] + 0.7152 * out[..., 1] + 0.0722 * out[..., 2]
    if r.highlight_desat > 0.0:
        hi_desat = r.highlight_desat * np.clip((y_out - 0.62) / 0.35, 0.0, 1.0)
        out = y_out[..., None] + (1.0 - hi_desat[..., None]) * (out - y_out[..., None])
    if r.shadow_desat > 0.0:
        sh_desat = r.shadow_desat * np.clip((0.38 - y_out) / 0.35, 0.0, 1.0)
        out = y_out[..., None] + (1.0 - sh_desat[..., None]) * (out - y_out[..., None])

    if abs(r.warmth) > 1e-9:
        mid = 4.0 * np.clip(y_out, 0.0, 1.0) * (1.0 - np.clip(y_out, 0.0, 1.0))
        w = r.warmth * mid * (1.0 - 0.35 * skin_w)
        out[..., 0] = np.clip(out[..., 0] + 0.5 * w, 0.0, 1.0)
        out[..., 1] = np.clip(out[..., 1] - 0.098 * w, 0.0, 1.0)
        out[..., 2] = np.clip(out[..., 2] - 0.5 * w, 0.0, 1.0)

    dy = (r.sky_luma * w_sky + r.foliage_luma * w_foliage + r.red_luma * w_red) * (
        0.25 + 0.75 * np.sin(np.pi * np.clip(y_out, 0.0, 1.0))
    )
    sat_adj = 1.0 + (r.sky_sat * w_sky + r.foliage_sat * w_foliage + r.red_sat * w_red) * (1.0 - 0.7 * skin_w)
    y_adj = np.clip(y_out + dy, 0.0, 1.0)
    out = y_adj[..., None] + sat_adj[..., None] * (out - y_out[..., None])

    if abs(r.red_highlight_hue) > 1e-6:
        hi_w = np.clip((y_out - 0.35) / 0.50, 0.0, 1.0) * w_red * (1.0 - 0.55 * skin_w)
        twist = r.red_highlight_hue * hi_w
        out[..., 1] = np.clip(out[..., 1] + twist * 0.22 * (out[..., 0] - out[..., 1]), 0.0, 1.0)
        out[..., 2] = np.clip(out[..., 2] - twist * 0.12 * (out[..., 0] - out[..., 2]), 0.0, 1.0)

    if abs(r.yellow_hue) > 1e-6:
        w_yellow = _hue_weight(hue_deg, 275.0, 40.0) * sat_mask * (1.0 - 0.5 * skin_w)
        y_twist = r.yellow_hue * w_yellow
        out[..., 0] = np.clip(out[..., 0] + y_twist * 0.15 * (out[..., 1] - out[..., 2]), 0.0, 1.0)
        out[..., 1] = np.clip(out[..., 1] - y_twist * 0.10 * (out[..., 1] - out[..., 2]), 0.0, 1.0)

    w_shad = np.clip(1.0 - y_adj / 0.45, 0.0, 1.0) ** 1.4
    w_hi = np.clip((y_adj - 0.48) / 0.48, 0.0, 1.0) ** 1.3
    d_r = r.shadow_warmth * w_shad + r.highlight_warmth * w_hi + 0.5 * (r.shadow_tint * w_shad + r.highlight_tint * w_hi)
    d_g = -0.6 * (r.shadow_tint * w_shad + r.highlight_tint * w_hi)
    d_b = -(r.shadow_warmth * w_shad + r.highlight_warmth * w_hi) + 0.5 * (r.shadow_tint * w_shad + r.highlight_tint * w_hi)
    anchor = np.clip(np.minimum(y_adj / 0.06, (1.0 - y_adj) / 0.04), 0.0, 1.0)
    out[..., 0] += d_r * anchor
    out[..., 1] += d_g * anchor
    out[..., 2] += d_b * anchor
    return np.clip(out, 0.0, 1.0)


# ---------------------------------------------------------------------------
# .cube parser, trilinear sampler, writer, and official Fuji LUT bridge
# ---------------------------------------------------------------------------

def trilinear_sample(table_rgb: np.ndarray, coords: np.ndarray) -> np.ndarray:
    """Trilinear interpolation over table[r, g, b, 3] for normalized coords in [0, 1]."""
    n = table_rgb.shape[0]
    pos = np.clip(coords, 0.0, 1.0) * (n - 1)
    i0 = np.floor(pos).astype(np.int32)
    i1 = np.minimum(i0 + 1, n - 1)
    f = pos - i0
    r0, g0, b0 = i0[..., 0], i0[..., 1], i0[..., 2]
    r1, g1, b1 = i1[..., 0], i1[..., 1], i1[..., 2]
    fr, fg, fb = f[..., 0:1], f[..., 1:2], f[..., 2:3]

    c000 = table_rgb[r0, g0, b0]
    c100 = table_rgb[r1, g0, b0]
    c010 = table_rgb[r0, g1, b0]
    c110 = table_rgb[r1, g1, b0]
    c001 = table_rgb[r0, g0, b1]
    c101 = table_rgb[r1, g0, b1]
    c011 = table_rgb[r0, g1, b1]
    c111 = table_rgb[r1, g1, b1]

    c00 = c000 * (1.0 - fr) + c100 * fr
    c10 = c010 * (1.0 - fr) + c110 * fr
    c01 = c001 * (1.0 - fr) + c101 * fr
    c11 = c011 * (1.0 - fr) + c111 * fr
    c0 = c00 * (1.0 - fg) + c10 * fg
    c1 = c01 * (1.0 - fg) + c11 * fg
    return c0 * (1.0 - fb) + c1 * fb


def parse_cube(path: Path) -> tuple[int, np.ndarray, str, str]:
    text = path.read_text(encoding="utf-8-sig")
    size = None
    title = path.stem
    rows = []
    header_lines = []
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        if line.startswith("#"):
            header_lines.append(line)
            continue
        parts = line.split()
        key = parts[0].upper()
        if key == "TITLE":
            title = line[5:].strip().strip('"')
        elif key == "LUT_3D_SIZE":
            size = int(parts[1])
        elif key.startswith("DOMAIN_") or key.startswith("LUT_"):
            continue
        else:
            rows.append([float(parts[0]), float(parts[1]), float(parts[2])])
    if size is None or len(rows) != size ** 3:
        raise ValueError(f"{path}: invalid 3D .cube (size={size}, rows={len(rows)})")
    arr = np.asarray(rows, dtype=np.float64)
    # .cube order is R fastest -> reshape (B, G, R, 3) -> transpose to (R, G, B, 3)
    table = arr.reshape(size, size, size, 3).transpose(2, 1, 0, 3).copy()
    return size, table, title, "\n".join(header_lines)


def write_cube(path: Path, table_rgb: np.ndarray, title: str, comments: list[str] | None = None) -> None:
    """Write Sony FX3-compatible .cube (R-fastest, LF, 6 decimals, 0..1 domain)."""
    size = table_rgb.shape[0]
    assert table_rgb.shape == (size, size, size, 3)
    assert np.isfinite(table_rgb).all(), f"Non-finite values in {title}"
    clamped = np.clip(table_rgb, 0.0, 1.0)
    lines = []
    if comments:
        lines.extend(f"# {c}" for c in comments)
    lines.append(f'TITLE "{title}"')
    lines.append(f"LUT_3D_SIZE {size}")
    lines.append("DOMAIN_MIN 0.000000 0.000000 0.000000")
    lines.append("DOMAIN_MAX 1.000000 1.000000 1.000000")
    # Transpose (R, G, B, 3) -> (B, G, R, 3) so R varies fastest in flat order
    flat = clamped.transpose(2, 1, 0, 3).reshape(-1, 3)
    lines.extend(f"{r:.6f} {g:.6f} {b:.6f}" for r, g, b in flat)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines) + "\n", encoding="ascii")


def bridge_official_fuji_cube(
    src_cube: Path,
    out_path: Path,
    fuji_space: str | None = None,
    sony_gamut: str = "S-Gamut3.Cine",
    ev_shift: float = 0.0,
    size: int = 33,
) -> Path:
    """Re-base an official Fujifilm F-Log / F-Log2 / F-Log2 C .cube onto Sony FX3 S-Log3."""
    _, src_table, src_title, hdr = parse_cube(src_cube)
    hdr_l = hdr.lower()
    if fuji_space is None:
        if "f-log2 c" in hdr_l or "flog2c" in hdr_l or "f-gamut c" in hdr_l:
            fuji_space = "flog2c-fgamutc"
        elif "f-log2" in hdr_l or "flog2" in hdr_l:
            fuji_space = "flog2-rec2020"
        elif "f-log" in hdr_l or "flog" in hdr_l:
            fuji_space = "flog-rec2020"
        else:
            raise ValueError(
                f"Could not detect Fujifilm space from {src_cube.name} headers; "
                "pass --fuji-space flog-rec2020 | flog2-rec2020 | flog2c-fgamutc"
            )

    if fuji_space == "flog2c-fgamutc":
        dst_gamut, curve = "F-Gamut C", FLOG2_CURVE
    elif fuji_space == "flog2-rec2020":
        dst_gamut, curve = "Rec.2020", FLOG2_CURVE
    elif fuji_space == "flog-rec2020":
        dst_gamut, curve = "Rec.2020", FLOG_CURVE
    else:
        raise ValueError(f"Unsupported fuji_space: {fuji_space}")

    ax = np.linspace(0.0, 1.0, size, dtype=np.float64)
    rr, gg, bb = np.meshgrid(ax, ax, ax, indexing="ij")
    grid_slog3 = np.stack([rr, gg, bb], axis=-1)

    lin_sony = slog3_decode(grid_slog3)
    if abs(ev_shift) > 1e-9:
        lin_sony = lin_sony * (2.0 ** ev_shift)
    m = gamut_matrix(sony_gamut, dst_gamut)
    lin_fuji = lin_sony @ m.T
    flog_codes = np.clip(flog_encode(lin_fuji, curve), 0.0, 1.0)
    out_table = trilinear_sample(src_table, flog_codes)

    title = out_path.stem[:48]
    write_cube(
        out_path,
        out_table,
        title=title,
        comments=[
            f"Bridged from {src_cube.name} ({fuji_space}) -> Sony S-Log3 / {sony_gamut} (EV {ev_shift:+.1f})",
            "Compatible with Sony ILME-FX3 User LUT (33-point .cube)",
        ],
    )
    return out_path


# ---------------------------------------------------------------------------
# Visual contact sheet renderer (S-Log3 test chart -> all 16 LUTs)
# ---------------------------------------------------------------------------

COLORCHECKER_SRGB = np.array([
    (115,  82,  68), (194, 150, 130), ( 98, 122, 157), ( 87, 108,  67), (133, 128, 177), (103, 189, 170),
    (214, 126,  44), ( 80,  91, 166), (193,  90,  99), ( 94,  60, 108), (157, 188,  64), (224, 163,  46),
    ( 56,  61, 150), ( 70, 148,  73), (175,  54,  60), (231, 199,  31), (187,  86, 149), (  8, 133, 161),
    (243, 243, 242), (200, 200, 200), (160, 160, 160), (122, 122, 121), ( 85,  85,  85), ( 52,  52,  52),
], dtype=np.float64) / 255.0


def _srgb_to_lin(v: np.ndarray) -> np.ndarray:
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def make_slog3_test_scene(w: int = 360, h: int = 230, gamut: str = "S-Gamut3.Cine") -> np.ndarray:
    """Build a synthetic scene-referred S-Log3 test card: sky/foliage/skin/highlights + ColorChecker."""
    lin709 = np.zeros((h, w, 3), dtype=np.float64)

    # Top strip (0..92): bright sky gradient (+3 EV specular sun to deep blue sky) + skin/foliage swatches
    y_norm = np.linspace(0.0, 1.0, 92)[:, None]
    x_norm = np.linspace(0.0, 1.0, w)[None, :]
    # Sky gradient with +3 EV highlight on left fading to deep sky blue on right
    exposure = 0.25 + 3.2 * ((1.0 - x_norm) ** 2.2) * (1.0 - 0.5 * y_norm)
    sky_r = exposure * (0.28 + 0.55 * (1.0 - x_norm))
    sky_g = exposure * (0.50 + 0.38 * (1.0 - x_norm))
    sky_b = exposure * (0.95 + 0.05 * (1.0 - x_norm))
    lin709[:92, :, 0] = sky_r
    lin709[:92, :, 1] = sky_g
    lin709[:92, :, 2] = sky_b

    # Exposure greyscale step wedge (-4 EV to +5 EV, 10 stops) at y=92..118
    for i in range(10):
        x0 = int(i * w / 10)
        x1 = int((i + 1) * w / 10)
        ev = -4.0 + i
        lin709[92:118, x0:x1, :] = 0.18 * (2.0 ** ev)

    # Bottom section (118..230): 24-patch ColorChecker at proper 18% reflectance scaling
    lin709[118:, :, :] = 0.04
    pad_x, pad_y = 12, 8
    cols, rows = 6, 4
    cell_w = (w - 2 * pad_x) // cols
    cell_h = (h - 118 - 2 * pad_y) // rows
    for idx, srgb in enumerate(COLORCHECKER_SRGB):
        r, c = divmod(idx, cols)
        y0 = 118 + pad_y + r * cell_h + 2
        y1 = y0 + cell_h - 4
        x0 = pad_x + c * cell_w + 2
        x1 = x0 + cell_w - 4
        lin709[y0:y1, x0:x1, :] = _srgb_to_lin(srgb) * 0.90

    m_709_to_src = gamut_matrix("Rec.709", gamut)
    lin_src = lin709 @ m_709_to_src.T
    return np.clip(slog3_encode(lin_src), 0.0, 1.0)


def render_contact_sheet(
    lut_entries: list[tuple[str, np.ndarray]],
    out_png: Path,
    gamut: str = "S-Gamut3.Cine",
) -> None:
    from PIL import Image, ImageDraw

    scene = make_slog3_test_scene(gamut=gamut)
    tile_w, tile_h = scene.shape[1], scene.shape[0]
    label_h = 26
    gap = 12
    cols = 4
    rows = math.ceil(len(lut_entries) / cols)
    canvas_w = gap + cols * (tile_w + gap)
    canvas_h = 44 + rows * (tile_h + label_h + gap) + gap

    canvas = Image.new("RGB", (canvas_w, canvas_h), (18, 18, 20))
    draw = ImageDraw.Draw(canvas)
    draw.text(
        (gap, 14),
        f"Sony FX3 S-Log3 / {gamut} -> 16 Film Simulation 33^3 .cube LUTs (bionz-x-research recipes)",
        fill=(235, 235, 240),
    )

    for idx, (label, table) in enumerate(lut_entries):
        r, c = divmod(idx, cols)
        x = gap + c * (tile_w + gap)
        y = 44 + r * (tile_h + label_h + gap)
        rendered = trilinear_sample(table, scene)
        rgb8 = np.clip(np.rint(rendered * 255.0), 0, 255).astype(np.uint8)
        tile_img = Image.fromarray(rgb8, mode="RGB")
        canvas.paste(tile_img, (x, y))
        draw.rectangle([x, y + tile_h, x + tile_w, y + tile_h + label_h], fill=(28, 28, 32))
        draw.text((x + 8, y + tile_h + 6), f"{idx + 1:02d}. {label}", fill=(240, 240, 245))

    canvas.save(out_png)


# ---------------------------------------------------------------------------
# Main CLI
# ---------------------------------------------------------------------------

def generate_all(out_root: Path, gamut: str = "S-Gamut3.Cine", ev_shift: float = 0.0, size: int = 33) -> list[dict[str, Any]]:
    luts_dir = out_root / "luts"
    sd_dir = out_root / "SD_CARD_COPY" / "PRIVATE" / "SONY" / "PRO" / "LUT"
    cf_dir = out_root / "CFEXPRESS_COPY" / "SONY" / "PRO" / "LUT"
    for d in (luts_dir, sd_dir, cf_dir):
        if d.exists():
            shutil.rmtree(d)
        d.mkdir(parents=True, exist_ok=True)

    ax = np.linspace(0.0, 1.0, size, dtype=np.float64)
    rr, gg, bb = np.meshgrid(ax, ax, ax, indexing="ij")
    grid_slog3 = np.stack([rr, gg, bb], axis=-1)

    base_rec709 = slog3_to_base_rec709(grid_slog3, gamut=gamut, ev_shift=ev_shift)

    # Probe points for numerical sanity check (Black 0.0, Mid-Grey 18%, White 90%, Specular +4 EV)
    probe_slog3 = slog3_encode(np.array([
        [0.0, 0.0, 0.0],
        [0.18, 0.18, 0.18],
        [0.90, 0.90, 0.90],
        [2.88, 2.88, 2.88],
    ], dtype=np.float64))

    summary = []
    preview_entries: list[tuple[str, np.ndarray]] = []

    for recipe in FX3_RECIPES:
        table = evaluate_recipe_3d(base_rec709, recipe)
        out_file = luts_dir / recipe.filename
        write_cube(
            out_file,
            table,
            title=out_file.stem,
            comments=[
                f"Sony ILME-FX3 User LUT ({size}x{size}x{size} .cube)",
                f"Input: S-Log3 / {gamut} (EV {ev_shift:+.1f}) -> Output: Rec.709 ({recipe.name})",
                "Recipe math from ivica00/bionz-x-research (MIT)",
            ],
        )
        shutil.copy2(out_file, sd_dir / recipe.filename)
        shutil.copy2(out_file, cf_dir / recipe.filename)
        probes = trilinear_sample(table, probe_slog3)
        summary.append({
            "file": recipe.filename,
            "name": recipe.name,
            "mid_grey": [round(float(v), 4) for v in probes[1]],
            "white_90": [round(float(v), 4) for v in probes[2]],
            "spec_4ev": [round(float(v), 4) for v in probes[3]],
            "bytes": out_file.stat().st_size,
        })
        preview_entries.append((recipe.name, table))

    # Slot 16: ARRI Classic Rec.709 (from bionz-x-research arri.py)
    arri_table = slog3_to_arri_classic709(grid_slog3, gamut=gamut, ev_shift=ev_shift)
    arri_name = "ARRI_Classic709_SL3.cube"
    arri_file = luts_dir / arri_name
    write_cube(
        arri_file,
        arri_table,
        title=arri_file.stem,
        comments=[
            f"Sony ILME-FX3 User LUT ({size}x{size}x{size} .cube)",
            f"Input: S-Log3 / {gamut} (EV {ev_shift:+.1f}) -> Output: ARRI Classic Rec.709",
            "Transform math from ivica00/bionz-x-research lut_core/arri.py (MIT)",
        ],
    )
    shutil.copy2(arri_file, sd_dir / arri_name)
    shutil.copy2(arri_file, cf_dir / arri_name)
    probes = trilinear_sample(arri_table, probe_slog3)
    summary.append({
        "file": arri_name,
        "name": "ARRI Classic Rec.709",
        "mid_grey": [round(float(v), 4) for v in probes[1]],
        "white_90": [round(float(v), 4) for v in probes[2]],
        "spec_4ev": [round(float(v), 4) for v in probes[3]],
        "bytes": arri_file.stat().st_size,
    })
    preview_entries.append(("ARRI Classic Rec.709", arri_table))

    render_contact_sheet(preview_entries, out_root / "preview_contact_sheet.png", gamut=gamut)
    return summary


def main() -> None:
    ap = argparse.ArgumentParser(description="Generate Sony FX3 S-Log3 33-point .cube Film Simulation LUTs.")
    ap.add_argument("--out", type=Path, default=Path(__file__).resolve().parent, help="Output directory")
    ap.add_argument("--gamut", choices=("S-Gamut3.Cine", "S-Gamut3"), default="S-Gamut3.Cine")
    ap.add_argument("--ev", type=float, default=0.0, help="Exposure compensation in stops (e.g. -1.0 for +1 EV ETTR)")
    ap.add_argument("--size", type=int, choices=(17, 33), default=33, help="3D LUT cube size (Sony FX3 supports 17 or 33)")
    ap.add_argument("--bridge", type=Path, help="Bridge an official Fujifilm .cube onto Sony FX3 S-Log3")
    ap.add_argument("--fuji-space", choices=("flog-rec2020", "flog2-rec2020", "flog2c-fgamutc"), default=None)
    args = ap.parse_args()

    if args.bridge:
        out_file = args.out / f"{args.bridge.stem}_FX3_SL3.cube"
        bridge_official_fuji_cube(
            args.bridge,
            out_file,
            fuji_space=args.fuji_space,
            sony_gamut=args.gamut,
            ev_shift=args.ev,
            size=args.size,
        )
        print(f"Bridged -> {out_file}")
        return

    rows = generate_all(args.out, gamut=args.gamut, ev_shift=args.ev, size=args.size)
    print(f"Generated {len(rows)} Sony FX3 {args.size}^3 .cube LUTs (S-Log3 / {args.gamut}, EV {args.ev:+.1f}):")
    for r in rows:
        mg = r["mid_grey"]
        w90 = r["white_90"]
        s4 = r["spec_4ev"]
        print(
            f"  {r['file']:30s}  18%={mg[0]:.3f}/{mg[1]:.3f}/{mg[2]:.3f}  "
            f"90%={w90[0]:.3f}/{w90[1]:.3f}/{w90[2]:.3f}  +4EV={s4[0]:.3f}  ({r['bytes']:,} B)"
        )


if __name__ == "__main__":
    main()
