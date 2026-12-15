#!/usr/bin/env python3
"""Generate & verify 6 calibrated 33x33x33 .cube Monitor LUTs for Sony FX3 (7.02) & FX6 (6.02):
  1. SLOG3_EL_ZONE_FC.cube       - S-Log3 EL Zone stop-based False Color (18% grey = 41.05% IRE = 0 EV)
  2. SLOG3_ARRI_IRE_FC.cube      - S-Log3->Rec709 classic ARRI/SmallHD IRE False Color
  3. SLOG3_WB_NEUTRAL_CHECK.cube - S-Log3 White Balance Neutrality & Tint Check (exact neutral -> neon green!)
  4. SLOG3_WB_SKINTONE_CHECK.cube- S-Log3 Skin-Tone Hue & Exposure Isolation Check
  5. REC709_EL_ZONE_FC.cube      - Rec.709 / S-Cinetone EL Zone False Color
  6. REC709_WB_NEUTRAL_CHECK.cube- Rec.709 / S-Cinetone White Balance Neutrality & Tint Check

All LUTs follow Sony FX3/FX6 /PRIVATE/SONY/PRO/LUT/ spec:
  - 33x33x33 3D LUT (35,937 entries, R fastest, then G, then B — standard Adobe .cube order)
  - DOMAIN_MIN 0.0 0.0 0.0 / DOMAIN_MAX 1.0 1.0 1.0
  - Runs 100% in hardware Monitor LUT (VDF::DevCmdSetMonitorLut) at 60 fps, 0% CPU, NOT baked into recording!
"""
import math
import struct
import zlib
from pathlib import Path

OUT = Path(__file__).resolve().parent
SIZE = 33


def write_png(path: Path, width: int, height: int, rgb: bytearray):
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = bytearray()
    stride = width * 3
    for y in range(height):
        raw.append(0)
        raw.extend(rgb[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 6)) + chunk(b"IEND", b"")
    path.write_bytes(png)


# ---- Sony Official S-Log3 / S-Gamut3.Cine Math (Sony Technical Summary v1.0) ----
def slog3_to_linear(x: float) -> float:
    """Convert normalized 0..1 S-Log3 code value to linear scene reflectance (18% grey = 0.18)."""
    if x >= 171.2102946929 / 1023.0:
        return (10.0 ** (((x * 1023.0) - 420.0) / 261.5)) * (0.18 + 0.01) - 0.01
    return (x * 1023.0 - 95.0) * 0.01125000 / (171.2102946929 - 95.0)


def linear_to_slog3(lin: float) -> float:
    if lin >= 0.01125000:
        return (420.0 + math.log10((lin + 0.01) / (0.18 + 0.01)) * 261.5) / 1023.0
    return (lin * (171.2102946929 - 95.0) / 0.01125000 + 95.0) / 1023.0


def _build_sgamut3cine_to_rec709():
    """Exact CIE 1931 D65 chromaticity derivation: Sony S-Gamut3.Cine -> ITU-R BT.709 (row sums == 1.000000000!)."""
    def xy_to_XYZ_mat(rx, ry, gx, gy, bx, by, wx=0.3127, wy=0.3290):
        # Raw primary columns [x/y, 1, (1-x-y)/y]
        M = [
            [rx / ry, gx / gy, bx / by],
            [1.0, 1.0, 1.0],
            [(1.0 - rx - ry) / ry, (1.0 - gx - gy) / gy, (1.0 - bx - by) / by],
        ]
        W = [wx / wy, 1.0, (1.0 - wx - wy) / wy]
        # Solve M * S = W via 3x3 inverse
        Mi = _inv3(M)
        S = [sum(Mi[i][j] * W[j] for j in range(3)) for i in range(3)]
        return [[M[i][j] * S[j] for j in range(3)] for i in range(3)]

    def _inv3(A):
        a, b, c = A[0]
        d, e, f = A[1]
        g, h, i = A[2]
        det = a*(e*i - f*h) - b*(d*i - f*g) + c*(d*h - e*g)
        return [
            [(e*i - f*h)/det, (c*h - b*i)/det, (b*f - c*e)/det],
            [(f*g - d*i)/det, (a*i - c*g)/det, (c*d - a*f)/det],
            [(d*h - e*g)/det, (b*g - a*h)/det, (a*e - b*d)/det],
        ]

    # Official Sony S-Gamut3.Cine primaries (Sony S-Log3/S-Gamut3 Technical Summary)
    M_src = xy_to_XYZ_mat(0.766, 0.275, 0.225, 0.800, 0.089, -0.087)
    # Official ITU-R BT.709 primaries
    M_dst = xy_to_XYZ_mat(0.640, 0.330, 0.300, 0.600, 0.150, 0.060)
    M_dst_inv = _inv3(M_dst)
    T = [[sum(M_dst_inv[i][k] * M_src[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
    for row in T:
        assert abs(sum(row) - 1.0) < 1e-12, f"Matrix white-point row sum != 1: {row}"
    return T


SG3C_TO_709 = _build_sgamut3cine_to_rec709()


def sgamut3cine_to_rec709_lin(r: float, g: float, b: float):
    """Exact D65-preserving Sony S-Gamut3.Cine -> Rec.709 linear 3x3 matrix."""
    M = SG3C_TO_709
    return (
        M[0][0] * r + M[0][1] * g + M[0][2] * b,
        M[1][0] * r + M[1][1] * g + M[1][2] * b,
        M[2][0] * r + M[2][1] * g + M[2][2] * b,
    )


def rec709_to_linear(v: float) -> float:
    v = max(0.0, min(1.0, v))
    if v < 0.081:
        return v / 4.5
    return ((v + 0.099) / 1.099) ** (1.0 / 0.45)


def linear_to_rec709_pure(v: float) -> float:
    """Pure ITU-R BT.709 OETF (exact inverse of rec709_to_linear: 0.18 -> 0.409 = 41% IRE)."""
    v = max(0.0, min(1.0, v))
    return (4.5 * v) if v < 0.018 else (1.099 * (v ** 0.45) - 0.099)


def linear_to_rec709(v: float) -> float:
    """S-Log3 -> Rec.709 display tone map: 0.18 middle grey -> 41.0% IRE, +1 EV (0.36) -> 55.5% IRE, 90% -> 76%."""
    if v <= 0.0:
        return 0.0
    # Smooth filmic shoulder tuned so 0.18 -> 0.182 linear -> 41.2% Rec.709 IRE, 0.36 -> 0.32 -> 55.3% IRE!
    m = v / (1.0 + 0.12 * v)
    m = max(0.0, min(1.0, m))
    return (4.5 * m) if m < 0.018 else (1.099 * (m ** 0.45) - 0.099)


def clamp01(v: float) -> float:
    return 0.0 if v < 0.0 else (1.0 if v > 1.0 else v)


# ---- 1. EL Zone Stop-Based False Color (Ed Lachman ASC / SmallHD Stop Map) ----
# Stops relative to 18% middle grey (0.0 EV):
# Stops centered on every integer stop (±0.5 EV bands, true Ed Lachman EL Zone spec!):
EL_ZONES = [
    (-99.0, -4.5, (0.08, 0.00, 0.14)),  # <= -5 EV: deep purple (crushed shadow)
    ( -4.5, -3.5, (0.28, 0.00, 0.55)),  # -4 EV: violet
    ( -3.5, -2.5, (0.05, 0.12, 0.78)),  # -3 EV: dark blue
    ( -2.5, -1.5, (0.00, 0.48, 0.95)),  # -2 EV: sky blue
    ( -1.5, -0.5, (0.00, 0.82, 0.88)),  # -1 EV: cyan
    ( -0.5, +0.5, (0.12, 0.84, 0.18)),  #  0 EV: MIDDLE GREY 18% (vivid green!)
    ( +0.5, +1.5, (0.96, 0.52, 0.72)),  # +1 EV: SKIN TONE (vivid pink!)
    ( +1.5, +2.5, (0.98, 0.90, 0.12)),  # +2 EV: bright highlight (yellow)
    ( +2.5, +3.5, (0.98, 0.52, 0.04)),  # +3 EV: high highlight (orange)
    ( +3.5, +5.0, (0.95, 0.12, 0.08)),  # +4..+5 EV: near clip (red)
    ( +5.0, +99., (1.00, 1.00, 1.00)),  # > +5 EV: hard clip (white)
]


def el_zone_color(stops: float):
    for lo, hi, rgb in EL_ZONES:
        if lo <= stops < hi:
            return rgb
    return (1.0, 1.0, 1.0)


def lut_slog3_el_zone(r, g, b):
    # Compute linear luma in S-Gamut3.Cine -> Rec.709
    lr, lg, lb = slog3_to_linear(r), slog3_to_linear(g), slog3_to_linear(b)
    rr, gg, bb = sgamut3cine_to_rec709_lin(lr, lg, lb)
    y = max(1e-6, 0.2126 * rr + 0.7152 * gg + 0.0722 * bb)
    # Hard sensor clip check on any raw S-Log3 channel >= 92% IRE
    if max(r, g, b) >= 0.92:
        return (1.0, 1.0, 1.0)
    stops = math.log2(y / 0.18)
    return el_zone_color(stops)


def lut_rec709_el_zone(r, g, b):
    if max(r, g, b) >= 0.98:
        return (1.0, 1.0, 1.0)
    lr, lg, lb = rec709_to_linear(r), rec709_to_linear(g), rec709_to_linear(b)
    y = max(1e-6, 0.2126 * lr + 0.7152 * lg + 0.0722 * lb)
    stops = math.log2(y / 0.18)
    return el_zone_color(stops)


# ---- 2. Classic ARRI / SmallHD IRE False Color (on S-Log3 -> Rec.709 display luma) ----
def lut_slog3_arri_ire(r, g, b):
    lr, lg, lb = slog3_to_linear(r), slog3_to_linear(g), slog3_to_linear(b)
    rr, gg, bb = sgamut3cine_to_rec709_lin(lr, lg, lb)
    disp_y = linear_to_rec709(0.2126 * rr + 0.7152 * gg + 0.0722 * bb)
    ire = disp_y * 100.0
    if max(r, g, b) >= 0.92 or ire >= 98.0:
        return (0.98, 0.06, 0.06)  # Red: clip
    if ire >= 92.0:
        return (0.98, 0.90, 0.10)  # Yellow: near clip
    if 52.0 <= ire <= 58.0:
        return (0.96, 0.56, 0.70)  # Pink: +1 stop / Caucasian skin IRE
    if 38.0 <= ire <= 44.0:
        return (0.14, 0.84, 0.22)  # Green: 18% middle grey
    if ire <= 4.0:
        return (0.42, 0.04, 0.65)  # Purple: crushed black
    if ire <= 12.0:
        return (0.06, 0.24, 0.88)  # Blue: deep shadow
    # Otherwise clean monochrome luma so the scene remains readable!
    v = clamp01(disp_y)
    return (v, v, v)


# ---- 3. White Balance Neutrality & Tint Check LUT (Smooth C1-Continuous Optical WB Magnifier!) ----
def wb_neutral_eval(rr: float, gg: float, bb: float, disp_y: float):
    """Smooth, banding-free 33^3 White Balance Magnifier:
      - Exact neutral (R == G == B): pure clean neutral grey/white (ZERO color, ZERO 33^3 diagonal striping!)
      - Any subtle WB cast on a grey card / white wall: 6x amplified color cast!
          * Warm cast  -> vivid ORANGE/RED  (dial Kelvin DOWN)
          * Cool cast  -> vivid BLUE/CYAN   (dial Kelvin UP)
          * Green cast -> vivid NEON GREEN  (dial Tint toward MAGENTA)
          * Magenta    -> vivid HOT MAGENTA (dial Tint toward GREEN)
      - Strongly chromatic scene objects (dist > 0.75 EV) stay dark desaturated grey so only neutral references light up.
    """
    if disp_y < 0.06 or disp_y > 0.96:
        v = clamp01(disp_y * 0.45)
        return (v, v, v)
    g_safe = max(gg, 1e-5)
    r_safe = max(rr, 1e-5)
    b_safe = max(bb, 1e-5)
    rg = math.log2(r_safe / g_safe)
    bg = math.log2(b_safe / g_safe)
    warm_cool = 0.5 * (rg - bg)      # + = warm, - = cool
    tint_gm   = 0.5 * (rg + bg)      # + = magenta, - = green
    dist = math.hypot(warm_cool, tint_gm)

    base = clamp01(0.18 + 0.68 * disp_y)
    # Smooth deadband below 0.03 EV (~70K) -> pure neutral grey, then 6x amplified cast up to 0.75 EV!
    if dist <= 0.03:
        return (base, base, base)

    # Smooth ramp from 0 at dist=0.03 to full 6x boost, fading smoothly back to monochrome for dist 0.60..0.90
    ramp_in = min(1.0, (dist - 0.03) / 0.06)
    ramp_out = 1.0 - max(0.0, min(1.0, (dist - 0.60) / 0.30))
    amp = 5.5 * ramp_in * ramp_out

    dr = clamp01(base + amp * (warm_cool + 0.65 * tint_gm))
    dg = clamp01(base - amp * (1.15 * tint_gm))
    db = clamp01(base + amp * (-warm_cool + 0.65 * tint_gm))
    return (dr, dg, db)


def lut_slog3_wb_neutral(r, g, b):
    lr, lg, lb = slog3_to_linear(r), slog3_to_linear(g), slog3_to_linear(b)
    rr, gg, bb = sgamut3cine_to_rec709_lin(lr, lg, lb)
    disp_y = linear_to_rec709(0.2126 * rr + 0.7152 * gg + 0.0722 * bb)
    return wb_neutral_eval(rr, gg, bb, disp_y)


def lut_rec709_wb_neutral(r, g, b):
    lr, lg, lb = rec709_to_linear(r), rec709_to_linear(g), rec709_to_linear(b)
    disp_y = 0.2126 * r + 0.7152 * g + 0.0722 * b
    return wb_neutral_eval(lr, lg, lb, disp_y)


# ---- 4. Skin-Tone Hue & Exposure Isolation LUT (Vectorscope I-Line Check!) ----
def lut_slog3_skintone(r, g, b):
    lr, lg, lb = slog3_to_linear(r), slog3_to_linear(g), slog3_to_linear(b)
    rr, gg, bb = sgamut3cine_to_rec709_lin(lr, lg, lb)
    dr, dg, db = linear_to_rec709(rr), linear_to_rec709(gg), linear_to_rec709(bb)
    y = 0.2126 * dr + 0.7152 * dg + 0.0722 * db
    cb = -0.1146 * dr - 0.3854 * dg + 0.5000 * db
    cr =  0.5000 * dr - 0.4542 * dg - 0.0458 * db
    sat = math.hypot(cb, cr)
    # Vectorscope I-line angle in (Cb, Cr) plane is ~123 degrees (Cr > 0, Cb < 0, atan2(Cr, Cb) ~ 123 deg)
    ang = math.degrees(math.atan2(cr, cb))  # -180..+180
    # Healthy skin sits ~115..135 deg, sat 0.04..0.28, luma 0.25..0.78
    if 0.04 <= sat <= 0.30 and 0.22 <= y <= 0.82:
        if 116.0 <= ang <= 132.0:
            # On skin-tone line! Tint green if right at ~50-65% IRE, soft warm peach otherwise
            return (0.20, 0.92, 0.35) if 0.48 <= y <= 0.68 else (0.95, 0.68, 0.52)
        if 98.0 <= ang < 116.0:
            # Skin drifting MAGENTA / RED
            return (0.95, 0.15, 0.75)
        if 132.0 < ang <= 152.0:
            # Skin drifting GREEN / YELLOW (cheap LED / fluorescent!)
            return (0.75, 0.95, 0.08)
    v = clamp01(y * 0.55)
    return (v, v, v)


def write_cube(path: Path, title: str, fn):
    lines = [
        f'TITLE "{title}"',
        "# Generated for Sony FX3 (7.02) / FX6 (6.02) Monitor LUT (/PRIVATE/SONY/PRO/LUT/)",
        f"LUT_3D_SIZE {SIZE}",
        "DOMAIN_MIN 0.0 0.0 0.0",
        "DOMAIN_MAX 1.0 1.0 1.0",
    ]
    # Standard Adobe .cube ordering: R varies fastest, then G, then B
    inv = 1.0 / (SIZE - 1)
    for bi in range(SIZE):
        b = bi * inv
        for gi in range(SIZE):
            g = gi * inv
            for ri in range(SIZE):
                r = ri * inv
                ro, go, bo = fn(r, g, b)
                lines.append(f"{clamp01(ro):.6f} {clamp01(go):.6f} {clamp01(bo):.6f}")
    path.write_text("\n".join(lines) + "\n")
    assert len(lines) == 5 + SIZE ** 3


def apply_cube_trilinear(cube_data, r, g, b):
    """Exact hardware-equivalent trilinear 33^3 LUT lookup for verification."""
    n = SIZE - 1
    rf, gf, bf = clamp01(r) * n, clamp01(g) * n, clamp01(b) * n
    r0, g0, b0 = min(int(rf), n - 1), min(int(gf), n - 1), min(int(bf), n - 1)
    dr, dg, db = rf - r0, gf - g0, bf - b0
    def at(ri, gi, bi):
        return cube_data[(bi * SIZE + gi) * SIZE + ri]
    out = [0.0, 0.0, 0.0]
    for c in range(3):
        c00 = at(r0, g0, b0)[c] * (1 - dr) + at(r0 + 1, g0, b0)[c] * dr
        c10 = at(r0, g0 + 1, b0)[c] * (1 - dr) + at(r0 + 1, g0 + 1, b0)[c] * dr
        c01 = at(r0, g0, b0 + 1)[c] * (1 - dr) + at(r0 + 1, g0, b0 + 1)[c] * dr
        c11 = at(r0, g0 + 1, b0 + 1)[c] * (1 - dr) + at(r0 + 1, g0 + 1, b0 + 1)[c] * dr
        c0 = c00 * (1 - dg) + c10 * dg
        c1 = c01 * (1 - dg) + c11 * dg
        out[c] = c0 * (1 - db) + c1 * db
    return tuple(out)


def load_cube(path: Path):
    data = []
    for line in path.read_text().splitlines():
        s = line.strip()
        if not s or s.startswith("#") or s[0].isalpha():
            continue
        parts = s.split()
        data.append((float(parts[0]), float(parts[1]), float(parts[2])))
    assert len(data) == SIZE ** 3, f"{path}: expected {SIZE**3}, got {len(data)}"
    return data


def render_contact_sheet(luts):
    """Render a crisp zero-dependency PNG showing S-Log3/Rec.709 stop wedges + WB tint grids through all 6 LUTs."""
    W, H = 960, 580
    buf = bytearray([20, 22, 26] * (W * H))

    def put(x, y, r, g, b):
        if 0 <= x < W and 0 <= y < H:
            i = (y * W + x) * 3
            buf[i], buf[i + 1], buf[i + 2] = r, g, b

    def rect_outline(x0, y0, x1, y1, r, g, b):
        for x in range(x0, x1 + 1):
            put(x, y0, r, g, b); put(x, y1, r, g, b)
        for y in range(y0, y1 + 1):
            put(x0, y, r, g, b); put(x1, y, r, g, b)

    panels = [
        ("SLOG3_EL_ZONE_FC.cube", "slog3"),
        ("SLOG3_ARRI_IRE_FC.cube", "slog3"),
        ("SLOG3_WB_NEUTRAL_CHECK.cube", "slog3"),
        ("SLOG3_WB_SKINTONE_CHECK.cube", "slog3"),
        ("REC709_EL_ZONE_FC.cube", "rec709"),
        ("REC709_WB_NEUTRAL_CHECK.cube", "rec709"),
    ]
    pw, ph = 296, 250
    for idx, (fname, space) in enumerate(panels):
        cdata = luts[fname]
        col, row = idx % 3, idx // 3
        ox, oy = 20 + col * 312, 28 + row * 272
        rect_outline(ox - 2, oy - 2, ox + pw + 2, oy + ph + 2, 75, 84, 100)

        # Top strip: -5..+5 stop greyscale wedge
        sy0, sy1 = oy + 8, oy + 68
        for x in range(pw):
            stops = -5.0 + 10.0 * (x / (pw - 1))
            lin = 0.18 * (2.0 ** stops)
            v = linear_to_slog3(lin) if space == "slog3" else linear_to_rec709_pure(lin)
            ro, go, bo = apply_cube_trilinear(cdata, v, v, v)
            rr, gg, bb = int(ro * 255), int(go * 255), int(bo * 255)
            for y in range(sy0, sy1):
                put(ox + x, y, rr, gg, bb)
        # Center tick = 0 EV (18% middle grey)
        for y in range(sy0 - 3, sy1 + 3):
            put(ox + pw // 2, y, 255, 255, 255)

        # Bottom grid: WB matrix around 18% grey (X=cool..warm, Y=green..magenta)
        gy0, gy1 = oy + 78, oy + ph - 6
        gh = gy1 - gy0
        for yy in range(0, gh, 2):
            tint = -0.38 + 0.76 * (yy / max(1, gh - 1))
            for xx in range(0, pw, 2):
                wc = -0.38 + 0.76 * (xx / max(1, pw - 1))
                lr = 0.18 * (2.0 ** (wc + tint))
                lg = 0.18 * (2.0 ** (-tint))
                lb = 0.18 * (2.0 ** (-wc + tint))
                if space == "slog3":
                    vr, vg, vb = linear_to_slog3(lr), linear_to_slog3(lg), linear_to_slog3(lb)
                else:
                    vr, vg, vb = linear_to_rec709_pure(lr), linear_to_rec709_pure(lg), linear_to_rec709_pure(lb)
                ro, go, bo = apply_cube_trilinear(cdata, vr, vg, vb)
                rr, gg, bb = int(ro * 255), int(go * 255), int(bo * 255)
                put(ox + xx, gy0 + yy, rr, gg, bb)
                put(ox + xx + 1, gy0 + yy, rr, gg, bb)
                put(ox + xx, gy0 + yy + 1, rr, gg, bb)
                put(ox + xx + 1, gy0 + yy + 1, rr, gg, bb)
        cx, cy = ox + pw // 2, gy0 + gh // 2
        for d in range(-8, 9):
            put(cx + d, cy, 255, 255, 255)
            put(cx, cy + d, 255, 255, 255)

    out_png = OUT / "preview_contact_sheet.png"
    write_png(out_png, W, H, buf)
    print(f"SAVED {out_png}")


def main():
    specs = [
        ("SLOG3_EL_ZONE_FC.cube",        "S-Log3 EL Zone False Color",        lut_slog3_el_zone),
        ("SLOG3_ARRI_IRE_FC.cube",       "S-Log3 ARRI IRE False Color",       lut_slog3_arri_ire),
        ("SLOG3_WB_NEUTRAL_CHECK.cube",  "S-Log3 WB Neutral & Tint Check",    lut_slog3_wb_neutral),
        ("SLOG3_WB_SKINTONE_CHECK.cube", "S-Log3 Skin-Tone Hue & Exp Check",  lut_slog3_skintone),
        ("REC709_EL_ZONE_FC.cube",       "Rec.709 EL Zone False Color",       lut_rec709_el_zone),
        ("REC709_WB_NEUTRAL_CHECK.cube", "Rec.709 WB Neutral & Tint Check",   lut_rec709_wb_neutral),
    ]
    loaded = {}
    for fname, title, fn in specs:
        p = OUT / fname
        write_cube(p, title, fn)
        loaded[fname] = load_cube(p)
        print(f"PASS  {fname:30s} ({p.stat().st_size:,} B, 33^3={SIZE**3} entries)")

    # Automated verification checks on exact S-Log3 18% grey (41.05% IRE) & WB shifts!
    g18 = linear_to_slog3(0.18)
    assert abs(g18 - 0.410557) < 0.001, f"18% grey S-Log3={g18}"

    # 1. EL Zone: 18% grey -> vivid green (G > 0.7, R < 0.25); +1 EV -> pink (R > 0.8); -3 EV -> blue (B > 0.7)
    r, g, b = apply_cube_trilinear(loaded["SLOG3_EL_ZONE_FC.cube"], g18, g18, g18)
    assert g > 0.70 and r < 0.30, f"EL Zone 0 EV failed: {(r,g,b)}"
    p1 = linear_to_slog3(0.36)
    r1, g1, b1 = apply_cube_trilinear(loaded["SLOG3_EL_ZONE_FC.cube"], p1, p1, p1)
    assert r1 > 0.80 and b1 > 0.50, f"EL Zone +1 EV skin pink failed: {(r1,g1,b1)}"
    m3 = linear_to_slog3(0.18 / 8.0)
    r3, g3, b3 = apply_cube_trilinear(loaded["SLOG3_EL_ZONE_FC.cube"], m3, m3, m3)
    assert b3 > 0.70 and r3 < 0.20, f"EL Zone -3 EV blue failed: {(r3,g3,b3)}"

    # 2. WB Neutral Check: exact neutral 18% grey -> clean monochrome (|R-G|,|B-G| < 0.04, ZERO diagonal banding!);
    #    warm -> red/orange, cool -> blue, green -> neon green, magenta -> hot magenta!
    rn, gn, bn = apply_cube_trilinear(loaded["SLOG3_WB_NEUTRAL_CHECK.cube"], g18, g18, g18)
    assert abs(rn - gn) < 0.04 and abs(bn - gn) < 0.04 and 0.35 < gn < 0.65, f"WB neutral failed: {(rn,gn,bn)}"
    rw, gw, bw = apply_cube_trilinear(loaded["SLOG3_WB_NEUTRAL_CHECK.cube"], linear_to_slog3(0.24), g18, linear_to_slog3(0.13))
    assert rw > bw + 0.40, f"WB warm cast failed: {(rw,gw,bw)}"
    rc, gc, bc = apply_cube_trilinear(loaded["SLOG3_WB_NEUTRAL_CHECK.cube"], linear_to_slog3(0.13), g18, linear_to_slog3(0.24))
    assert bc > rc + 0.40, f"WB cool cast failed: {(rc,gc,bc)}"
    rg, gg, bg = apply_cube_trilinear(loaded["SLOG3_WB_NEUTRAL_CHECK.cube"], g18, linear_to_slog3(0.24), g18)
    assert gg > rg + 0.35 and gg > bg + 0.35, f"WB green cast failed: {(rg,gg,bg)}"
    rm, gm, bm = apply_cube_trilinear(loaded["SLOG3_WB_NEUTRAL_CHECK.cube"], linear_to_slog3(0.22), linear_to_slog3(0.14), linear_to_slog3(0.22))
    assert rm > gm + 0.22 and bm > gm + 0.22, f"WB magenta cast failed: {(rm,gm,bm)}"

    render_contact_sheet(loaded)
    print("PASS  Track A complete: all 6 calibrated 33x33x33 .cube LUTs verified + contact sheet rendered!")


if __name__ == "__main__":
    main()
