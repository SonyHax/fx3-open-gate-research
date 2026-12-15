/*
 * test_scopes.c — Unit tests, speed benchmark & pixel-exact visual compositor for og_scopes.c
 */
#include "og_scopes.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static float lin_to_slog3(float lin) {
    if (lin >= 0.01125f) return (420.0f + log10f((lin + 0.01f) / 0.19f) * 261.5f) / 1023.0f;
    return (lin * (171.21029f - 95.0f) / 0.01125f + 95.0f) / 1023.0f;
}

static uint8_t clamp_u8(float v) {
    if (v < 0.0f) return 0;
    if (v > 255.0f) return 255;
    return (uint8_t)(v + 0.5f);
}

static void rgb01_to_yuv_full(float r, float g, float b, uint8_t *y, uint8_t *u, uint8_t *v) {
    float yf =  0.2126f * r + 0.7152f * g + 0.0722f * b;
    float uf = -0.1146f * r - 0.3854f * g + 0.5000f * b;
    float vf =  0.5000f * r - 0.4542f * g - 0.0458f * b;
    *y = clamp_u8(yf * 255.0f);
    *u = clamp_u8(128.0f + uf * 255.0f);
    *v = clamp_u8(128.0f + vf * 255.0f);
}

/* Build a rich 640x480 S-Log3 NV12 synthetic cinema scene:
 * - Top band: -4..+4 EV smooth exposure ramp
 * - Middle-left: SMPTE-like saturated color patches (tests Vectorscope + RGB Parade!)
 * - Center: 18% grey card (optionally warm/green shifted to test WB HUD!)
 * - Middle-right: +1 EV skin-tone portrait patch
 */
static void make_test_nv12(uint8_t *y_buf, uint8_t *uv_buf, uint32_t w, uint32_t h, float r_mul, float g_mul, float b_mul) {
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            float lr, lg, lb;
            if (y < h / 3) {
                /* Smooth -4..+4.5 EV stop gradient across width */
                float stops = -4.0f + 8.5f * ((float)x / (float)(w - 1));
                float lin = 0.18f * powf(2.0f, stops);
                lr = lin; lg = lin; lb = lin;
            } else if (x > w / 2 - 70 && x < w / 2 + 70 && y > h / 2 - 60 && y < h / 2 + 60) {
                /* Center 18% grey card with configurable WB cast */
                lr = 0.18f * r_mul;
                lg = 0.18f * g_mul;
                lb = 0.18f * b_mul;
            } else if (x < w / 3) {
                /* Saturated color bars (R, Yl, G, Cy, B, Mg) at ~0.35 linear */
                int bar = (int)((x * 6) / (w / 3));
                const float cols[6][3] = {
                    {0.55f, 0.08f, 0.08f}, {0.55f, 0.50f, 0.08f}, {0.08f, 0.52f, 0.10f},
                    {0.08f, 0.48f, 0.55f}, {0.08f, 0.10f, 0.58f}, {0.52f, 0.08f, 0.52f}
                };
                lr = cols[bar % 6][0]; lg = cols[bar % 6][1]; lb = cols[bar % 6][2];
            } else if (x > (2 * w) / 3) {
                /* +1 EV skin-tone patch (~0.36 linear, warm peach hue on I-line) */
                lr = 0.46f; lg = 0.31f; lb = 0.23f;
            } else {
                /* Mid-shadow background (-1.2 EV) */
                lr = 0.08f; lg = 0.085f; lb = 0.095f;
            }
            float sr = lin_to_slog3(lr), sg = lin_to_slog3(lg), sb = lin_to_slog3(lb);
            uint8_t y8, u8, v8;
            rgb01_to_yuv_full(sr, sg, sb, &y8, &u8, &v8);
            y_buf[y * w + x] = y8;
            if ((y & 1u) == 0 && (x & 1u) == 0) {
                uv_buf[(y >> 1) * w + x]     = u8;
                uv_buf[(y >> 1) * w + x + 1] = v8;
            }
        }
    }
}

static void save_composited_ppm(const char *path, const uint8_t *y_buf, const uint8_t *uv_buf,
                                const uint16_t *osd, uint32_t w, uint32_t h) {
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            float yf = y_buf[y * w + x] / 255.0f;
            float uf = (uv_buf[(y >> 1) * w + (x & ~1u)] - 128.0f) / 255.0f;
            float vf = (uv_buf[(y >> 1) * w + (x & ~1u) + 1] - 128.0f) / 255.0f;
            float br = yf + 1.5748f * vf;
            float bg = yf - 0.1873f * uf - 0.4681f * vf;
            float bb = yf + 1.8556f * uf;
            if (br < 0) br = 0; if (br > 1) br = 1;
            if (bg < 0) bg = 0; if (bg > 1) bg = 1;
            if (bb < 0) bb = 0; if (bb > 1) bb = 1;

            uint16_t px = osd[y * w + x];
            float or_ = ((px >> 12) & 0xF) / 15.0f;
            float og_ = ((px >>  8) & 0xF) / 15.0f;
            float ob_ = ((px >>  4) & 0xF) / 15.0f;
            float oa_ = ( px        & 0xF) / 15.0f;
            uint8_t rgb[3] = {
                clamp_u8((br * (1.0f - oa_) + or_ * oa_) * 255.0f),
                clamp_u8((bg * (1.0f - oa_) + og_ * oa_) * 255.0f),
                clamp_u8((bb * (1.0f - oa_) + ob_ * oa_) * 255.0f),
            };
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}

int main(void) {
    const uint32_t W = 640, H = 480;
    uint8_t  *y_buf  = calloc(W * H, 1);
    uint8_t  *uv_buf = calloc(W * H / 2, 1);
    uint16_t *osd    = calloc(W * H, sizeof(uint16_t));
    assert(y_buf && uv_buf && osd);

    /* Test 1: Neutral 18% S-Log3 grey card -> 41.1% IRE, 0.0 EV, WB LOCKED! */
    make_test_nv12(y_buf, uv_buf, W, H, 1.0f, 1.0f, 1.0f);
    og_yuv_frame_t fr = { y_buf, uv_buf, W, H, W, W, OG_YUV_NV12, OG_GAMMA_SLOG3, 1 };
    og_scope_cfg_t cfg_scopes = {
        OG_SCOPE_WAVEFORM | OG_SCOPE_PARADE | OG_SCOPE_VECTORSCOPE | OG_SCOPE_SPOT_HUD, 11, 11
    };
    og_telemetry_t tel;
    assert(og_scopes_render(&fr, osd, W, H, &cfg_scopes, 1, &tel) == 0);
    printf("TEST 1 (Neutral 18%% S-Log3): IRE=%.1f%% EV=%+.2f dK=%+.0fK dGM=%+.1f locked=%u clip=%u%%\n",
           tel.ire_pct, tel.stops_ev, tel.delta_kelvin, tel.delta_gm, tel.wb_locked, tel.clip_pct);
    assert(fabsf(tel.ire_pct - 41.1f) < 1.5f);
    assert(fabsf(tel.stops_ev) < 0.15f);
    assert(tel.wb_locked == 1);

    /* Test 2: Warm + green-shifted grey card -> detects +Kelvin AND green tint! */
    make_test_nv12(y_buf, uv_buf, W, H, 1.18f, 1.08f, 0.84f);
    assert(og_scopes_render(&fr, osd, W, H, &cfg_scopes, 1, &tel) == 0);
    printf("TEST 2 (Warm+Green cast):    IRE=%.1f%% EV=%+.2f dK=%+.0fK dGM=%+.1f locked=%u\n",
           tel.ire_pct, tel.stops_ev, tel.delta_kelvin, tel.delta_gm, tel.wb_locked);
    assert(tel.delta_kelvin > 300.0f && tel.delta_gm < -1.5f && tel.wb_locked == 0);
    save_composited_ppm("/tmp/preview_scopes_hud.ppm", y_buf, uv_buf, osd, W, H);

    /* Test 3: Full-screen EL Zone False Color + Spot HUD */
    make_test_nv12(y_buf, uv_buf, W, H, 1.0f, 1.0f, 1.0f);
    og_scope_cfg_t cfg_fc = { OG_SCOPE_FALSE_COLOR | OG_SCOPE_SPOT_HUD, 10, 12 };
    assert(og_scopes_render(&fr, osd, W, H, &cfg_fc, 1, &tel) == 0);
    save_composited_ppm("/tmp/preview_false_color_hud.ppm", y_buf, uv_buf, osd, W, H);

    /* Test 4: YUYV packed 4:2:2 parity */
    uint8_t *yuyv = calloc(W * H * 2, 1);
    for (uint32_t y = 0; y < H; y++) {
        for (uint32_t x = 0; x < W; x += 2) {
            uint8_t *d = yuyv + (y * W + x) * 2;
            d[0] = y_buf[y * W + x];
            d[1] = uv_buf[(y >> 1) * W + x];
            d[2] = y_buf[y * W + x + 1];
            d[3] = uv_buf[(y >> 1) * W + x + 1];
        }
    }
    og_yuv_frame_t fr_yuyv = { yuyv, NULL, W, H, W * 2, 0, OG_YUV_YUYV, OG_GAMMA_SLOG3, 1 };
    og_telemetry_t tel_yuyv;
    assert(og_scopes_render(&fr_yuyv, osd, W, H, &cfg_scopes, 1, &tel_yuyv) == 0);
    assert(fabsf(tel_yuyv.ire_pct - tel.ire_pct) < 0.1f && tel_yuyv.wb_locked == 1);
    printf("TEST 4 (YUYV 4:2:2 parity):  PASS (IRE=%.1f%%)\n", tel_yuyv.ire_pct);

    /* Test 5: Real captured FX3 7.02 Bank-8 10-bit comp=5 blocks (bright wall, edge 0xe2, warm patch, dark) */
    static const uint8_t k_fx3_c5_hdrs[6][8] = {
        { 0xf7, 0x58, 0xdc, 0x75, 0x75, 0x21, 0x47, 0xc0 }, /* Y=284(71) Cb=535(133) Cr=471(117) */
        { 0xa3, 0xf5, 0x11, 0x77, 0x36, 0x21, 0x56, 0xc0 }, /* Y=344(86) Cb=531(132) Cr=476(119) */
        { 0x7f, 0xcf, 0xe2, 0x11, 0xc2, 0x4f, 0x02, 0xe2 }, /* edge 0xe2: Y=295(73), hold Cb/Cr */
        { 0x6a, 0x35, 0x4d, 0xf8, 0x98, 0xe0, 0x19, 0xc0 }, /* dark: Y=103(25) Cb=521(130) Cr=496(124) */
        { 0x47, 0xa9, 0x21, 0x0c, 0x6b, 0xdf, 0x2a, 0xc0 }, /* warm: Y=171(42) Cb=502(125) Cr=536(134) */
        { 0xdf, 0xeb, 0x7e, 0xfa, 0x0c, 0xb4, 0x00, 0x45 }, /* 0x45: Y=90(22), hold Cb/Cr */
    };
    uint8_t c5_row[60 * 40];
    memset(c5_row, 0, sizeof(c5_row));
    for (int bx = 0; bx < 60; bx++) memcpy(c5_row + bx * 40, k_fx3_c5_hdrs[bx % 6], 8);
    uint8_t c5_uyvy[240 * 96 * 2];
    uint32_t ex = og_decode_comp5_row(c5_row, 60, c5_uyvy);
    assert(ex == 40u); /* 4 of 6 blocks per group are 0xc0 */
    /* Verify exact 8-bit decoded UYVY values for all 6 real FX3 blocks */
    assert(c5_uyvy[0*8+1] == 71 && c5_uyvy[0*8+0] == 133 && c5_uyvy[0*8+2] == 117);
    assert(c5_uyvy[1*8+1] == 86 && c5_uyvy[1*8+0] == 132 && c5_uyvy[1*8+2] == 119);
    assert(c5_uyvy[2*8+1] == 73 && c5_uyvy[2*8+0] == 132 && c5_uyvy[2*8+2] == 119);
    assert(c5_uyvy[3*8+1] == 25 && c5_uyvy[3*8+0] == 130 && c5_uyvy[3*8+2] == 124);
    assert(c5_uyvy[4*8+1] == 42 && c5_uyvy[4*8+0] == 125 && c5_uyvy[4*8+2] == 134);
    assert(c5_uyvy[5*8+1] == 22 && c5_uyvy[5*8+0] == 125 && c5_uyvy[5*8+2] == 134);
    for (int r = 1; r < 96; r++) memcpy(c5_uyvy + r * 480, c5_uyvy, 480);
    og_yuv_frame_t fr_c5 = { c5_uyvy, NULL, 240, 96, 480, 0, OG_YUV_UYVY, OG_GAMMA_SLOG3, 1 };
    og_telemetry_t tel_c5;
    assert(og_scopes_render(&fr_c5, osd, W, H, &cfg_scopes, 1, &tel_c5) == 0);
    assert(og_scopes_render(&fr_c5, osd, W, H, &cfg_fc, 1, &tel_c5) == 0);
    assert(osd[10 * W + 320] == 0);        /* top Sony HUD untouched */
    assert(osd[460 * W + 320] == 0);       /* bottom Sony HUD untouched */
    assert(osd[240 * W + 600] != 0);       /* full widescreen False Color (not 1:1 cropped!) */
    assert(osd[80 * W + 16] != 0);         /* EL Zone legend drawn inside visible viewport */
    assert(tel_c5.ire_pct > 15.0f && tel_c5.ire_pct < 35.0f);
    printf("TEST 5 (FX3 7.02 comp=5):    PASS (ex=%u/60 IRE=%.1f%% dK=%+.0f)\n", ex, tel_c5.ire_pct, tel_c5.delta_kelvin);

    /* Benchmark: 50 frames of full scopes (WFM + RGB Parade + Vectorscope + Spot HUD) */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < 50; i++) og_scopes_render(&fr, osd, W, H, &cfg_scopes, 1, &tel);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = ((t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / 50.0;
    printf("BENCH  (WFM+Parade+Vec+HUD): %.3f ms/frame on host (~%.1f ms est. Cortex-A35)\n", ms, ms * 5.0);

    free(yuyv); free(y_buf); free(uv_buf); free(osd);
    printf("ALL TESTS PASSED!\n");
    return 0;
}
