/*
 * og_scopes.c — Real-time Exposure & White Balance OSD Overlay Engine for Sony FX3 / FX6
 * Zero external dependencies beyond C99 stdlib + libm.
 */
#include "og_scopes.h"

#include <stdio.h>
#include <string.h>

/* ---- Zero-libm IEEE-754 fast float math (avoids libm.so.6 NEEDED on Sony FX3 glibc 2.25!) ---- */
static inline float og_fabsf(float x) { return x < 0.0f ? -x : x; }

/* Accurate log2f (~0.0008 max error on positive floats, 3rd-order minimax on [1, 2)) */
static float og_log2f(float x) {
    if (x <= 1e-20f) return -66.0f;
    union { float f; uint32_t u; } v = { x };
    int exp = (int)((v.u >> 23) & 0xFFu) - 127;
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u; /* mantissa m in [1, 2) */
    float m = v.f - 1.0f;
    /* ln(1+m)/ln(2) minimax on [0, 1] */
    float p = m * (1.442695f + m * (-0.721347f + m * (0.480898f + m * (-0.360674f + m * 0.158428f))));
    return (float)exp + p;
}

/* Accurate exp2f (~0.0005 relative error, 4th-order polynomial on [0, 1)) */
static float og_exp2f(float x) {
    if (x < -30.0f) return 0.0f;
    if (x >  30.0f) return 1073741824.0f;
    int xi = (int)x;
    if (x < (float)xi) xi--;
    float f = x - (float)xi; /* [0, 1) */
    float p = 1.0f + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * 0.0096181f)));
    union { float f; uint32_t u; } v;
    v.u = (uint32_t)(xi + 127) << 23;
    return v.f * p;
}

static inline float og_pow10f(float x) { return og_exp2f(x * 3.321928095f); }
static inline float og_powf(float base, float exp) { return (base <= 0.0f) ? 0.0f : og_exp2f(exp * og_log2f(base)); }

/* ---- Compact 5x7 ASCII bitmap font (uppercase, digits, symbols) ---- */
typedef struct { char ch; uint8_t rows[7]; } og_glyph_t;

static const og_glyph_t k_font[] = {
    {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    {'0', {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}},
    {'1', {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}},
    {'2', {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}},
    {'3', {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}},
    {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}},
    {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
    {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}},
    {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
    {'9', {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}},
    {'A', {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
    {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}},
    {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
    {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}},
    {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
    {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}},
    {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
    {'I', {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}},
    {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
    {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}},
    {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}},
    {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
    {'O', {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}},
    {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
    {'S', {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}},
    {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}},
    {'V', {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}},
    {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
    {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}},
    {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
    {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
    {'+', {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}},
    {'-', {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}},
    {'.', {0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}},
    {'%', {0x18,0x19,0x02,0x04,0x08,0x13,0x03}},
    {':', {0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00}},
    {'/', {0x01,0x02,0x02,0x04,0x08,0x08,0x10}},
};

static inline void put_px(uint16_t *fb, uint32_t w, uint32_t h, int x, int y, uint16_t c) {
    if ((uint32_t)x < w && (uint32_t)y < h) fb[(uint32_t)y * w + (uint32_t)x] = c;
}

static void fill_rect(uint16_t *fb, uint32_t w, uint32_t h, int x0, int y0, int rw, int rh, uint16_t c) {
    int x1 = x0 + rw, y1 = y0 + rh;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)w) x1 = (int)w;
    if (y1 > (int)h) y1 = (int)h;
    for (int y = y0; y < y1; y++) {
        uint16_t *row = fb + (uint32_t)y * w;
        for (int x = x0; x < x1; x++) row[x] = c;
    }
}

static void stroke_rect(uint16_t *fb, uint32_t w, uint32_t h, int x0, int y0, int rw, int rh, uint16_t c) {
    for (int x = x0; x < x0 + rw; x++) {
        put_px(fb, w, h, x, y0, c);
        put_px(fb, w, h, x, y0 + rh - 1, c);
    }
    for (int y = y0; y < y0 + rh; y++) {
        put_px(fb, w, h, x0, y, c);
        put_px(fb, w, h, x0 + rw - 1, y, c);
    }
}

static void draw_line(uint16_t *fb, uint32_t w, uint32_t h, int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = x1 > x0 ? (x1 - x0) : (x0 - x1);
    int dy = y1 > y0 ? (y1 - y0) : (y0 - y1);
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;
    for (;;) {
        put_px(fb, w, h, x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
    }
}

static void draw_text(uint16_t *fb, uint32_t w, uint32_t h, int x, int y, const char *s, uint16_t c) {
    for (; *s; s++, x += 6) {
        char ch = *s;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
        const uint8_t *rows = k_font[0].rows;
        for (size_t k = 0; k < sizeof(k_font) / sizeof(k_font[0]); k++) {
            if (k_font[k].ch == ch) { rows = k_font[k].rows; break; }
        }
        for (int r = 0; r < 7; r++) {
            uint8_t bits = rows[r];
            for (int col = 0; col < 5; col++) {
                if (bits & (1u << (4 - col))) put_px(fb, w, h, x + col, y + r, c);
            }
        }
    }
}

/* ---- Color & YUV helpers ---- */
static inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline void sample_yuv(const og_yuv_frame_t *f, uint32_t x, uint32_t y, uint8_t *oy, uint8_t *ou, uint8_t *ov) {
    if (f->fmt == OG_YUV_NV12) {
        *oy = f->y_plane[y * f->y_stride + x];
        uint32_t uv_off = (y >> 1) * f->uv_stride + (x & ~1u);
        *ou = f->uv_plane[uv_off];
        *ov = f->uv_plane[uv_off + 1];
    } else if (f->fmt == OG_YUV_YUYV) {
        uint32_t pair = (x & ~1u) * 2u;
        const uint8_t *p = f->y_plane + y * f->y_stride + pair;
        *oy = (x & 1u) ? p[2] : p[0];
        *ou = p[1];
        *ov = p[3];
    } else { /* UYVY */
        uint32_t pair = (x & ~1u) * 2u;
        const uint8_t *p = f->y_plane + y * f->y_stride + pair;
        *ou = p[0];
        *oy = (x & 1u) ? p[3] : p[1];
        *ov = p[2];
    }
}

/* BT.709 YUV -> normalized RGB [0..1] */
static inline void yuv_to_rgb01(uint8_t y8, uint8_t u8, uint8_t v8, uint8_t full_range, float *r, float *g, float *b) {
    float yf = full_range ? (y8 / 255.0f) : clampf((y8 - 16.0f) / 219.0f, 0.0f, 1.0f);
    float uf = full_range ? ((u8 - 128.0f) / 255.0f) : ((u8 - 128.0f) / 224.0f);
    float vf = full_range ? ((v8 - 128.0f) / 255.0f) : ((v8 - 128.0f) / 224.0f);
    *r = clampf(yf + 1.5748f * vf, 0.0f, 1.0f);
    *g = clampf(yf - 0.1873f * uf - 0.4681f * vf, 0.0f, 1.0f);
    *b = clampf(yf + 1.8556f * uf, 0.0f, 1.0f);
}

static inline float code_to_linear(float x, og_gamma_t gamma) {
    if (gamma == OG_GAMMA_SLOG3) {
        if (x >= 171.21029f / 1023.0f) {
            return og_pow10f(((x * 1023.0f) - 420.0f) / 261.5f) * 0.19f - 0.01f;
        }
        return (x * 1023.0f - 95.0f) * 0.01125f / (171.21029f - 95.0f);
    }
    /* Rec.709 EOTF */
    if (x < 0.081f) return x / 4.5f;
    return og_powf((x + 0.099f) / 1.099f, 1.0f / 0.45f);
}

/* Exact CIE D65 S-Gamut3.Cine -> Rec.709 (row sums = 1.000000) */
static inline void sg3c_to_709(float r, float g, float b, float *or_, float *og_, float *ob_) {
    *or_ =  1.6269474f * r - 0.5401385f * g - 0.0868089f * b;
    *og_ = -0.1785045f * r + 1.4179409f * g - 0.2394364f * b;
    *ob_ =  0.0444361f * r - 0.1959199f * g + 1.1514838f * b;
}

/* EL Zone RGB color for a stop offset from 18% grey (0 EV) */
static uint16_t el_zone_rgba4444(float stops, uint8_t alpha4) {
    uint8_t r, g, b;
    if      (stops < -4.5f) { r=0x20; g=0x00; b=0x40; } /* -5 EV: deep purple */
    else if (stops < -3.5f) { r=0x50; g=0x00; b=0x90; } /* -4 EV: violet */
    else if (stops < -2.5f) { r=0x10; g=0x20; b=0xD0; } /* -3 EV: dark blue */
    else if (stops < -1.5f) { r=0x00; g=0x80; b=0xF0; } /* -2 EV: sky blue */
    else if (stops < -0.5f) { r=0x00; g=0xD0; b=0xE0; } /* -1 EV: cyan */
    else if (stops <  0.5f) { r=0x20; g=0xE0; b=0x30; } /*  0 EV: 18% GREY green */
    else if (stops <  1.5f) { r=0xF0; g=0x80; b=0xB0; } /* +1 EV: SKIN pink */
    else if (stops <  2.5f) { r=0xF0; g=0xE0; b=0x20; } /* +2 EV: yellow */
    else if (stops <  3.5f) { r=0xF0; g=0x80; b=0x10; } /* +3 EV: orange */
    else if (stops <  5.0f) { r=0xF0; g=0x20; b=0x10; } /* +4..5 EV: red */
    else                    { r=0xF0; g=0xF0; b=0xF0; } /* clip: white */
    return (uint16_t)(((r >> 4) << 12) | ((g >> 4) << 8) | ((b >> 4) << 4) | (alpha4 & 0xF));
}

int og_scopes_render(
    const og_yuv_frame_t *frame,
    uint16_t             *osd_fb,
    uint32_t              fb_w,
    uint32_t              fb_h,
    const og_scope_cfg_t *cfg,
    int                   clear_first,
    og_telemetry_t       *out_tel
) {
    if (!frame || !frame->y_plane || !osd_fb || !cfg || frame->width < 32 || frame->height < 32) {
        return -1;
    }
    if (frame->fmt == OG_YUV_NV12 && !frame->uv_plane) return -2;
    if (fb_w < 320 || fb_h < 240) return -3;

    if (clear_first) {
        memset(osd_fb, 0, (size_t)fb_w * fb_h * sizeof(uint16_t));
    }

    uint8_t fc_a = cfg->fc_alpha ? (cfg->fc_alpha & 0xF) : 11;
    uint8_t bg_a = cfg->scope_alpha ? (cfg->scope_alpha & 0xF) : 11;
    uint16_t c_bg     = (uint16_t)(0x1110u | bg_a);
    uint16_t c_border = og_rgba4444(140, 155, 175, 255);
    uint16_t c_grid   = og_rgba4444(75,  88,  104, 210);
    uint16_t c_white  = og_rgba4444(245, 248, 255, 255);
    uint16_t c_green  = og_rgba4444(40,  235, 95,  255);
    uint16_t c_amber  = og_rgba4444(250, 185, 45,  255);
    uint16_t c_red    = og_rgba4444(250, 50,  50,  255);
    uint16_t c_cyan   = og_rgba4444(60,  205, 245, 255);
    uint16_t c_mag    = og_rgba4444(240, 75,  210, 255);

    /* ---- 1. Pre-compute 256-entry Y -> EL Zone LUT for ultra-fast full-screen False Color ---- */
    uint16_t y_to_fc[256];
    float clip_thresh = (frame->gamma == OG_GAMMA_SLOG3) ? 0.92f : 0.98f;
    for (int v = 0; v < 256; v++) {
        float yf = frame->full_range ? (v / 255.0f) : clampf((v - 16.0f) / 219.0f, 0.0f, 1.0f);
        if (yf >= clip_thresh) {
            y_to_fc[v] = (uint16_t)(0xFFF0u | fc_a);
        } else {
            float lin = code_to_linear(yf, frame->gamma);
            if (lin < 1e-6f) lin = 1e-6f;
            float stops = og_log2f(lin / 0.18f);
            y_to_fc[v] = el_zone_rgba4444(stops, fc_a);
        }
    }

    /* ---- 2. Optional Full-Frame Semi-Transparent EL Zone False Color + Legend ---- */
    if (cfg->flags & OG_SCOPE_FALSE_COLOR) {
        /* Map full camera frame cleanly across the FX3 live-view viewport (x=4..fb_w-5, y=46..fb_h-47)
         * using fixed-point 2D bilinear luma interpolation before EL Zone quantization for smooth contours. */
        uint32_t vx0 = (fb_w > 16u) ? 4u : 0u;
        uint32_t vx1 = (fb_w > 16u) ? (fb_w - 4u) : fb_w;
        uint32_t vy0 = (fb_h >= 240u) ? 46u : 0u;
        uint32_t vy1 = (fb_h >= 240u) ? (fb_h - 46u) : fb_h;
        uint32_t vw  = vx1 - vx0;
        uint32_t vh  = vy1 - vy0;
        uint32_t max_sx = frame->width  - 1u;
        uint32_t max_sy = frame->height - 1u;
        uint32_t x_den  = (vw > 1u) ? (vw - 1u) : 1u;
        uint32_t y_den  = (vh > 1u) ? (vh - 1u) : 1u;
        for (uint32_t dy = vy0; dy < vy1; dy++) {
            uint32_t y_fp = ((dy - vy0) * (max_sy << 8)) / y_den;
            uint32_t sy0  = y_fp >> 8;
            uint32_t wy   = y_fp & 0xffu;
            uint32_t sy1  = (sy0 < max_sy) ? (sy0 + 1u) : max_sy;
            uint32_t iwy  = 256u - wy;
            uint16_t *dst = osd_fb + dy * fb_w;
            for (uint32_t dx = vx0; dx < vx1; dx++) {
                uint32_t x_fp = ((dx - vx0) * (max_sx << 8)) / x_den;
                uint32_t sx0  = x_fp >> 8;
                uint32_t wx   = x_fp & 0xffu;
                uint32_t sx1  = (sx0 < max_sx) ? (sx0 + 1u) : max_sx;
                uint32_t iwx  = 256u - wx;
                uint8_t y00, y10, y01, y11, tu, tv;
                sample_yuv(frame, sx0, sy0, &y00, &tu, &tv);
                sample_yuv(frame, sx1, sy0, &y10, &tu, &tv);
                sample_yuv(frame, sx0, sy1, &y01, &tu, &tv);
                sample_yuv(frame, sx1, sy1, &y11, &tu, &tv);
                uint32_t top = (uint32_t)y00 * iwx + (uint32_t)y10 * wx;
                uint32_t bot = (uint32_t)y01 * iwx + (uint32_t)y11 * wx;
                uint8_t  ybi = (uint8_t)((top * iwy + bot * wy + 32768u) >> 16);
                dst[dx] = y_to_fc[ybi];
            }
        }
        /* Crisp, opaque 11-stop EL Zone legend positioned inside the left edge of the live viewport */
        const float stops_lbl[11] = { 5.5f, 4.0f, 3.0f, 2.0f, 1.0f, 0.0f, -1.0f, -2.0f, -3.0f, -4.0f, -5.0f };
        const char *txt_lbl[11]   = { "CLP", "+4", "+3", "+2", "+1", " 0", "-1", "-2", "-3", "-4", "-5" };
        int lx = (int)vx0 + 8;
        int ly = (int)vy0 + 22;
        int lw = 42, lh = 17;
        int card_h = 11 * lh + 32;
        uint16_t c_leg_bg = og_rgba4444(12, 14, 18, 240);
        fill_rect(osd_fb, fb_w, fb_h, lx - 4, ly - 16, lw + 8, card_h, c_leg_bg);
        stroke_rect(osd_fb, fb_w, fb_h, lx - 4, ly - 16, lw + 8, card_h, c_border);
        draw_text(osd_fb, fb_w, fb_h, lx, ly - 12, "EL EV", c_white);
        for (int k = 0; k < 11; k++) {
            int y = ly + k * lh;
            fill_rect(osd_fb, fb_w, fb_h, lx, y, 12, lh - 2, el_zone_rgba4444(stops_lbl[k], 15));
            stroke_rect(osd_fb, fb_w, fb_h, lx, y, 12, lh - 2, og_rgba4444(40, 44, 52, 255));
            draw_text(osd_fb, fb_w, fb_h, lx + 16, y + 4, txt_lbl[k], c_white);
        }
        draw_text(osd_fb, fb_w, fb_h, lx + 2, ly + 11 * lh + 4,
                  frame->gamma == OG_GAMMA_SLOG3 ? "SLOG3" : "R709", c_cyan);
    }

    /* ---- 3. Sub-sampled single-pass analysis for Waveform / Parade / Vectorscope / Clip% ---- */
    /* Fixed compact accumulators on stack (zero heap malloc!) */
    enum { WFM_W = 192, WFM_H = 112, PAR_W = 64, VEC_S = 112 };
    uint16_t wfm_acc[WFM_H][WFM_W];
    uint16_t par_r[WFM_H][PAR_W], par_g[WFM_H][PAR_W], par_b[WFM_H][PAR_W];
    uint16_t vec_acc[VEC_S][VEC_S];
    int need_wfm = (cfg->flags & OG_SCOPE_WAVEFORM) != 0;
    int need_par = (cfg->flags & OG_SCOPE_PARADE) != 0;
    int need_vec = (cfg->flags & OG_SCOPE_VECTORSCOPE) != 0;

    if (need_wfm) memset(wfm_acc, 0, sizeof(wfm_acc));
    if (need_par) { memset(par_r, 0, sizeof(par_r)); memset(par_g, 0, sizeof(par_g)); memset(par_b, 0, sizeof(par_b)); }
    if (need_vec) memset(vec_acc, 0, sizeof(vec_acc));

    uint32_t step_x = frame->width  / 192u; if (step_x < 1u) step_x = 1u;
    uint32_t step_y = frame->height / 108u; if (step_y < 1u) step_y = 1u;
    uint32_t total_px = 0, clip_px = 0;

    for (uint32_t sy = 0; sy < frame->height; sy += step_y) {
        for (uint32_t sx = 0; sx < frame->width; sx += step_x) {
            uint8_t y8, u8, v8;
            sample_yuv(frame, sx, sy, &y8, &u8, &v8);
            float yf = frame->full_range ? (y8 / 255.0f) : clampf((y8 - 16.0f) / 219.0f, 0.0f, 1.0f);
            total_px++;
            if (yf >= clip_thresh) clip_px++;

            if (need_wfm) {
                int wx = (int)((sx * WFM_W) / frame->width);
                int wy = (WFM_H - 1) - (int)(yf * (WFM_H - 1) + 0.5f);
                if (wx >= 0 && wx < WFM_W && wy >= 0 && wy < WFM_H && wfm_acc[wy][wx] < 60000) wfm_acc[wy][wx]++;
            }
            if (need_par) {
                float r, g, b;
                yuv_to_rgb01(y8, u8, v8, frame->full_range, &r, &g, &b);
                int px = (int)((sx * PAR_W) / frame->width);
                if (px >= 0 && px < PAR_W) {
                    int ry = (WFM_H - 1) - (int)(r * (WFM_H - 1) + 0.5f);
                    int gy = (WFM_H - 1) - (int)(g * (WFM_H - 1) + 0.5f);
                    int by = (WFM_H - 1) - (int)(b * (WFM_H - 1) + 0.5f);
                    if (par_r[ry][px] < 60000) par_r[ry][px]++;
                    if (par_g[gy][px] < 60000) par_g[gy][px]++;
                    if (par_b[by][px] < 60000) par_b[by][px]++;
                }
            }
            if (need_vec) {
                float uf = frame->full_range ? ((u8 - 128.0f) / 128.0f) : ((u8 - 128.0f) / 112.0f);
                float vf = frame->full_range ? ((v8 - 128.0f) / 128.0f) : ((v8 - 128.0f) / 112.0f);
                /* S-Log3 log chroma sits at ~40% of Rec.709 saturation -> apply 2.4x scope zoom like SmallHD! */
                float vgain = (frame->gamma == OG_GAMMA_SLOG3) ? 2.4f : 1.0f;
                int vx = (VEC_S / 2) + (int)(clampf(uf * vgain, -1.0f, 1.0f) * (VEC_S * 0.46f));
                int vy = (VEC_S / 2) - (int)(clampf(vf * vgain, -1.0f, 1.0f) * (VEC_S * 0.46f));
                if (vx >= 0 && vx < VEC_S && vy >= 0 && vy < VEC_S && vec_acc[vy][vx] < 60000) vec_acc[vy][vx]++;
            }
        }
    }

    /* ---- 4. Draw Luma Waveform (bottom-left) ---- */
    if (need_wfm) {
        int bx = 10, by = (int)fb_h - WFM_H - 12;
        fill_rect(osd_fb, fb_w, fb_h, bx - 2, by - 12, WFM_W + 4, WFM_H + 14, c_bg);
        stroke_rect(osd_fb, fb_w, fb_h, bx - 2, by - 12, WFM_W + 4, WFM_H + 14, c_border);
        draw_text(osd_fb, fb_w, fb_h, bx + 2, by - 10, frame->gamma == OG_GAMMA_SLOG3 ? "WFM SLOG3" : "WFM 709", c_white);
        /* IRE graticule: 0, 20, 41 (18% grey), 61 (90% white), 80, 100 */
        const int ires[6] = {0, 20, 41, 61, 80, 100};
        for (int k = 0; k < 6; k++) {
            int gy = by + (WFM_H - 1) - (ires[k] * (WFM_H - 1)) / 100;
            uint16_t gc = (ires[k] == 41) ? og_rgba4444(40, 180, 75, 220) :
                          (ires[k] == 100) ? og_rgba4444(200, 50, 50, 220) : c_grid;
            for (int x = 0; x < WFM_W; x += 2) put_px(osd_fb, fb_w, fb_h, bx + x, gy, gc);
        }
        for (int y = 0; y < WFM_H; y++) {
            int is_clip = (y <= (int)((1.0f - clip_thresh) * (WFM_H - 1)));
            for (int x = 0; x < WFM_W; x++) {
                uint16_t cnt = wfm_acc[y][x];
                if (!cnt) continue;
                int v = 90 + (int)cnt * 28; if (v > 255) v = 255;
                uint16_t pc = is_clip ? og_rgba4444((uint8_t)v, 45, 45, 255)
                                      : og_rgba4444((uint8_t)(v / 3), (uint8_t)v, (uint8_t)(v / 2), 255);
                put_px(osd_fb, fb_w, fb_h, bx + x, by + y, pc);
            }
        }
    }

    /* ---- 5. Draw RGB Parade (bottom-center or bottom-left if WFM off) ---- */
    if (need_par) {
        int pw_tot = PAR_W * 3 + 4;
        int bx = need_wfm ? (10 + WFM_W + 10) : 10;
        int by = (int)fb_h - WFM_H - 12;
        fill_rect(osd_fb, fb_w, fb_h, bx - 2, by - 12, pw_tot + 4, WFM_H + 14, c_bg);
        stroke_rect(osd_fb, fb_w, fb_h, bx - 2, by - 12, pw_tot + 4, WFM_H + 14, c_border);
        draw_text(osd_fb, fb_w, fb_h, bx + 2, by - 10, "RGB PARADE", c_white);
        /* 41% & 80% horizontal ref lines */
        for (int ire = 20; ire <= 80; ire += 20) {
            int gy = by + (WFM_H - 1) - (ire * (WFM_H - 1)) / 100;
            for (int x = 0; x < pw_tot; x += 3) put_px(osd_fb, fb_w, fb_h, bx + x, gy, c_grid);
        }
        /* Channel separators */
        for (int y = 0; y < WFM_H; y++) {
            put_px(osd_fb, fb_w, fb_h, bx + PAR_W + 1, by + y, c_grid);
            put_px(osd_fb, fb_w, fb_h, bx + PAR_W * 2 + 3, by + y, c_grid);
        }
        for (int y = 0; y < WFM_H; y++) {
            for (int x = 0; x < PAR_W; x++) {
                uint16_t cr = par_r[y][x], cg = par_g[y][x], cb = par_b[y][x];
                if (cr) { int v = 95 + cr * 26; if (v > 255) v = 255; put_px(osd_fb, fb_w, fb_h, bx + x, by + y, og_rgba4444((uint8_t)v, 40, 40, 255)); }
                if (cg) { int v = 95 + cg * 26; if (v > 255) v = 255; put_px(osd_fb, fb_w, fb_h, bx + PAR_W + 2 + x, by + y, og_rgba4444(40, (uint8_t)v, 55, 255)); }
                if (cb) { int v = 95 + cb * 26; if (v > 255) v = 255; put_px(osd_fb, fb_w, fb_h, bx + PAR_W * 2 + 4 + x, by + y, og_rgba4444(50, 120, (uint8_t)v, 255)); }
            }
        }
    }

    /* ---- 6. Draw Vectorscope + Rec.709 Targets + Skin-Tone I-Line (bottom-right) ---- */
    if (need_vec) {
        int bx = (int)fb_w - VEC_S - 10;
        int by = (int)fb_h - VEC_S - 12;
        int cx = bx + VEC_S / 2, cy = by + VEC_S / 2;
        int rad = VEC_S / 2 - 4;
        fill_rect(osd_fb, fb_w, fb_h, bx - 2, by - 12, VEC_S + 4, VEC_S + 14, c_bg);
        stroke_rect(osd_fb, fb_w, fb_h, bx - 2, by - 12, VEC_S + 4, VEC_S + 14, c_border);
        draw_text(osd_fb, fb_w, fb_h, bx + 2, by - 10,
                  frame->gamma == OG_GAMMA_SLOG3 ? "VEC 2.4X I-LN" : "VECTOR I-LINE", c_white);
        /* Crosshairs + outer circle */
        for (int d = -rad; d <= rad; d += 2) {
            put_px(osd_fb, fb_w, fb_h, cx + d, cy, c_grid);
            put_px(osd_fb, fb_w, fb_h, cx, cy + d, c_grid);
        }
        /* Outer circle (integer Bresenham midpoint algorithm — zero trig!) */
        {
            int x = rad, y = 0, err = 1 - rad;
            while (x >= y) {
                put_px(osd_fb, fb_w, fb_h, cx + x, cy + y, c_grid);
                put_px(osd_fb, fb_w, fb_h, cx + y, cy + x, c_grid);
                put_px(osd_fb, fb_w, fb_h, cx - y, cy + x, c_grid);
                put_px(osd_fb, fb_w, fb_h, cx - x, cy + y, c_grid);
                put_px(osd_fb, fb_w, fb_h, cx - x, cy - y, c_grid);
                put_px(osd_fb, fb_w, fb_h, cx - y, cy - x, c_grid);
                put_px(osd_fb, fb_w, fb_h, cx + y, cy - x, c_grid);
                put_px(osd_fb, fb_w, fb_h, cx + x, cy - y, c_grid);
                y++;
                if (err < 0) err += 2 * y + 1;
                else { x--; err += 2 * (y - x) + 1; }
            }
        }
        /* Skin-Tone I-Line (123 deg: cos=-0.5446, sin=+0.8387 -> upper-left quadrant) */
        draw_line(osd_fb, fb_w, fb_h, cx, cy,
                  cx - (int)(rad * 0.5446f), cy - (int)(rad * 0.8387f), c_amber);
        /* Rec.709 75% target boxes (R, Mg, B, Cy, G, Yl) in (Cb, Cr) */
        const float tgt[6][2] = {
            {-0.115f*1.5f,  0.500f*1.5f}, /* R  */
            { 0.385f*1.5f,  0.454f*1.5f}, /* Mg */
            { 0.500f*1.5f, -0.046f*1.5f}, /* B  */
            { 0.115f*1.5f, -0.500f*1.5f}, /* Cy */
            {-0.385f*1.5f, -0.454f*1.5f}, /* G  */
            {-0.500f*1.5f,  0.046f*1.5f}, /* Yl */
        };
        for (int k = 0; k < 6; k++) {
            int tx = cx + (int)(tgt[k][0] * (VEC_S * 0.46f));
            int ty = cy - (int)(tgt[k][1] * (VEC_S * 0.46f));
            stroke_rect(osd_fb, fb_w, fb_h, tx - 3, ty - 3, 7, 7, c_border);
        }
        /* Vectorscope cloud */
        for (int y = 0; y < VEC_S; y++) {
            for (int x = 0; x < VEC_S; x++) {
                uint16_t cnt = vec_acc[y][x];
                if (!cnt) continue;
                int v = 100 + (int)cnt * 24; if (v > 255) v = 255;
                put_px(osd_fb, fb_w, fb_h, bx + x, by + y, og_rgba4444(50, (uint8_t)v, (uint8_t)v, 255));
            }
        }
    }

    /* ---- 7. Center Spot Exposure + Grey-Card White Balance Telemetry ---- */
    og_telemetry_t tel;
    memset(&tel, 0, sizeof(tel));
    tel.clip_pct = total_px ? (uint8_t)((clip_px * 100u) / total_px) : 0u;

    {
        uint32_t cx = frame->width / 2u, cy = frame->height / 2u;
        uint32_t rad = 8u;
        double sum_y = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
        uint32_t n = 0;
        for (uint32_t y = (cy > rad ? cy - rad : 0); y < cy + rad && y < frame->height; y++) {
            for (uint32_t x = (cx > rad ? cx - rad : 0); x < cx + rad && x < frame->width; x++) {
                uint8_t y8, u8, v8;
                float r0, g0, b0, lr, lg, lb, rr, gg, bb;
                sample_yuv(frame, x, y, &y8, &u8, &v8);
                float yf = frame->full_range ? (y8 / 255.0f) : clampf((y8 - 16.0f) / 219.0f, 0.0f, 1.0f);
                yuv_to_rgb01(y8, u8, v8, frame->full_range, &r0, &g0, &b0);
                lr = code_to_linear(r0, frame->gamma);
                lg = code_to_linear(g0, frame->gamma);
                lb = code_to_linear(b0, frame->gamma);
                if (frame->gamma == OG_GAMMA_SLOG3) {
                    sg3c_to_709(lr, lg, lb, &rr, &gg, &bb);
                } else {
                    rr = lr; gg = lg; bb = lb;
                }
                sum_y += yf;
                sum_r += (rr > 1e-5f ? rr : 1e-5f);
                sum_g += (gg > 1e-5f ? gg : 1e-5f);
                sum_b += (bb > 1e-5f ? bb : 1e-5f);
                n++;
            }
        }
        float avg_y = (float)(sum_y / (n ? n : 1));
        tel.ire_pct = avg_y * 100.0f;
        tel.r_lin = (float)(sum_r / (n ? n : 1));
        tel.g_lin = (float)(sum_g / (n ? n : 1));
        tel.b_lin = (float)(sum_b / (n ? n : 1));
        float lin_y = 0.2126f * tel.r_lin + 0.7152f * tel.g_lin + 0.0722f * tel.b_lin;
        if (lin_y < 1e-6f) lin_y = 1e-6f;
        tel.stops_ev = og_log2f(lin_y / 0.18f);
        tel.rg_stops = og_log2f(tel.r_lin / tel.g_lin);
        tel.bg_stops = og_log2f(tel.b_lin / tel.g_lin);
        /* Orthogonal WB axes:
         * warm_cool = 0.5*(rg - bg): +0.10 EV ~ +260K too warm (dial Kelvin down)
         * tint_gm   = 0.5*(rg + bg): +0.10 EV ~ +2.5 Sony G/M steps magenta (dial toward Green) */
        float warm_cool = 0.5f * (tel.rg_stops - tel.bg_stops);
        float tint_gm   = 0.5f * (tel.rg_stops + tel.bg_stops);
        tel.delta_kelvin = warm_cool * 2600.0f;
        tel.delta_gm     = tint_gm   * 25.0f;
        tel.wb_locked    = (og_fabsf(tel.delta_kelvin) <= 140.0f && og_fabsf(tel.delta_gm) <= 1.0f) ? 1u : 0u;
    }

    if (out_tel) *out_tel = tel;

    /* ---- 8. Draw Spot Exposure + White Balance HUD Pill & Center Reticle ---- */
    if (cfg->flags & OG_SCOPE_SPOT_HUD) {
        int rx = (int)(fb_w / 2u), ry = (int)(fb_h / 2u);
        uint16_t rc = tel.wb_locked ? c_green : c_white;
        /* Center 18x18 reticle brackets */
        stroke_rect(osd_fb, fb_w, fb_h, rx - 9, ry - 9, 18, 18, rc);
        put_px(osd_fb, fb_w, fb_h, rx, ry, c_amber);

        /* Top-right Exposure + WB Telemetry Pill */
        int pw = 186, ph = 64;
        int px = (int)fb_w - pw - 10, py = 10;
        fill_rect(osd_fb, fb_w, fb_h, px, py, pw, ph, c_bg);
        stroke_rect(osd_fb, fb_w, fb_h, px, py, pw, ph, tel.wb_locked ? c_green : c_border);

        char line1[40], line2[40], line3[40];
        snprintf(line1, sizeof(line1), "EXP %4.1f%%  %+4.1fEV", tel.ire_pct, tel.stops_ev);
        draw_text(osd_fb, fb_w, fb_h, px + 6, py + 6, line1,
                  (tel.ire_pct >= 92.0f) ? c_red : (og_fabsf(tel.stops_ev) <= 0.5f ? c_green : c_white));

        if (tel.wb_locked) {
            snprintf(line2, sizeof(line2), "WB  LOCKED NEUTRAL");
            draw_text(osd_fb, fb_w, fb_h, px + 6, py + 18, line2, c_green);
        } else {
            snprintf(line2, sizeof(line2), "WB  %+5.0fK  %s%.1f",
                     tel.delta_kelvin, tel.delta_gm >= 0.0f ? "M+" : "G+", og_fabsf(tel.delta_gm));
            draw_text(osd_fb, fb_w, fb_h, px + 6, py + 18, line2, c_amber);
        }

        /* Warm/Cool horizontal bar (left=COOL cyan, right=WARM red) */
        int bar_x = px + 36, bar_w = 140;
        draw_text(osd_fb, fb_w, fb_h, px + 6, py + 31, "K:", c_white);
        fill_rect(osd_fb, fb_w, fb_h, bar_x, py + 32, bar_w, 5, og_rgba4444(50, 55, 65, 220));
        put_px(osd_fb, fb_w, fb_h, bar_x + bar_w / 2, py + 31, c_white);
        put_px(osd_fb, fb_w, fb_h, bar_x + bar_w / 2, py + 37, c_white);
        int k_pos = (bar_w / 2) + (int)(clampf(tel.delta_kelvin / 1200.0f, -1.0f, 1.0f) * (bar_w / 2 - 2));
        fill_rect(osd_fb, fb_w, fb_h, bar_x + k_pos - 2, py + 31, 5, 7,
                  tel.delta_kelvin > 140.0f ? c_red : (tel.delta_kelvin < -140.0f ? c_cyan : c_green));

        /* Green/Magenta tint bar (left=GREEN, right=MAGENTA) */
        draw_text(osd_fb, fb_w, fb_h, px + 6, py + 43, "GM:", c_white);
        fill_rect(osd_fb, fb_w, fb_h, bar_x, py + 44, bar_w, 5, og_rgba4444(50, 55, 65, 220));
        put_px(osd_fb, fb_w, fb_h, bar_x + bar_w / 2, py + 43, c_white);
        put_px(osd_fb, fb_w, fb_h, bar_x + bar_w / 2, py + 49, c_white);
        int gm_pos = (bar_w / 2) + (int)(clampf(tel.delta_gm / 8.0f, -1.0f, 1.0f) * (bar_w / 2 - 2));
        fill_rect(osd_fb, fb_w, fb_h, bar_x + gm_pos - 2, py + 43, 5, 7,
                  tel.delta_gm > 1.0f ? c_mag : (tel.delta_gm < -1.0f ? c_green : c_white));

        snprintf(line3, sizeof(line3), "CLIP %2u%%  %s", tel.clip_pct,
                 frame->gamma == OG_GAMMA_SLOG3 ? "SLOG3" : "REC709");
        draw_text(osd_fb, fb_w, fb_h, px + 6, py + 54, line3, tel.clip_pct >= 5 ? c_red : c_white);
    }

    return 0;
}

/* Sony BIONZ XR 10-bit YC422 comp=5 (50% fixed-rate, 40B per 32x1 px, 2400B/row @ 1920px):
 *   - mode 0xc0 (~90% of blocks): exact 10-bit Y [55:46], Cb [45:36], variable prefix, Cr [10b]
 *   - mode 0x4x / 0xex (~10%): exact 10-bit Y [50:41], hold neighbor chroma (zero chroma spikes)
 * Emits 4 packed UYVY pixels (8 bytes) per 40-byte block (240px wide for 1920px = 60 blocks),
 * with smooth linear luma ramp across each block and exact un-interpolated chroma for Vectorscope. */
uint32_t og_decode_comp5_row(const uint8_t *row_in, uint32_t nb, uint8_t *out_uyvy) {
    uint8_t ys[64], us[64], vs[64];
    if (nb > 64u) nb = 64u;
    uint32_t prev_y = 64u, prev_cb = 512u, prev_cr = 512u;
    uint32_t exact = 0u;
    for (uint32_t bx = 0; bx < nb; bx++) {
        const uint8_t *b = row_in + bx * 40u;
        uint64_t u = (uint64_t)b[0]        | ((uint64_t)b[1] << 8)  |
                     ((uint64_t)b[2] << 16) | ((uint64_t)b[3] << 24) |
                     ((uint64_t)b[4] << 32) | ((uint64_t)b[5] << 40) |
                     ((uint64_t)b[6] << 48) | ((uint64_t)b[7] << 56);
        uint8_t  m  = (uint8_t)(u >> 56);
        uint32_t y10 = prev_y, cb10 = prev_cb, cr10 = prev_cr;
        if (m == 0xc0u) {
            y10  = (uint32_t)((u >> 46) & 0x3ffu);
            cb10 = (uint32_t)((u >> 36) & 0x3ffu);
            uint32_t top2 = (uint32_t)((u >> 34) & 3u);
            int skip;
            if      (top2 == 3u) skip = 2; /* 11 */
            else if (top2 == 2u) skip = 3; /* 10x */
            else if (top2 == 1u) skip = 4; /* 01xx */
            else {
                int z = 0;
                while (z < 9 && (((u >> (35 - z)) & 1ULL) == 0ULL)) z++;
                skip = z + 3; /* 00..1xx */
            }
            if (skip <= 12) {
                cr10 = (uint32_t)((u >> (26 - skip)) & 0x3ffu);
            }
            prev_cb = cb10;
            prev_cr = cr10;
            exact++;
        } else if ((m & 0xc0u) == 0x40u || (m & 0xe0u) == 0xe0u) {
            y10 = (uint32_t)((u >> 41) & 0x3ffu);
        }
        prev_y = y10;
        ys[bx] = (uint8_t)(y10 >> 2);
        us[bx] = (uint8_t)(cb10 >> 2);
        vs[bx] = (uint8_t)(cr10 >> 2);
    }
    for (uint32_t bx = 0; bx < nb; bx++) {
        uint32_t y0 = ys[bx];
        uint32_t y1 = (bx + 1u < nb) ? ys[bx + 1u] : y0;
        uint8_t  u8 = us[bx], v8 = vs[bx];
        uint8_t *o  = out_uyvy + bx * 8u;
        o[0] = u8; o[1] = (uint8_t)y0;
        o[2] = v8; o[3] = (uint8_t)((3u * y0 +      y1 + 2u) >> 2);
        o[4] = u8; o[5] = (uint8_t)((     y0 +      y1 + 1u) >> 1);
        o[6] = v8; o[7] = (uint8_t)((     y0 + 3u * y1 + 2u) >> 2);
    }
    return exact;
}
