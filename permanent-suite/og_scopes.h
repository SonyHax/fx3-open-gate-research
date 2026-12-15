/*
 * og_scopes.h — Real-time Exposure & White Balance OSD Overlay Engine for Sony FX3 / FX6
 * Renders directly to GRM RGBA4444 OSD buffers (640x480 on FX3; scalable to FX6) from live-view YUV.
 * Zero external dependencies — C99 portable (host clang + aarch64-linux-musl Cortex-A35).
 */
#ifndef OG_SCOPES_H
#define OG_SCOPES_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Overlay feature flags (combinable bitmask) */
#define OG_SCOPE_WAVEFORM     (1u << 0)  /* Luma waveform (bottom-left) */
#define OG_SCOPE_PARADE       (1u << 1)  /* RGB parade (bottom-center/left) */
#define OG_SCOPE_VECTORSCOPE  (1u << 2)  /* Vectorscope w/ Skin-Tone I-line (bottom-right) */
#define OG_SCOPE_FALSE_COLOR  (1u << 3)  /* Full-frame semi-transparent EL Zone False Color + legend */
#define OG_SCOPE_SPOT_HUD     (1u << 4)  /* Center reticle + live IRE / EV stops / dK / dGM WB pill */

typedef enum {
    OG_YUV_NV12   = 0,  /* Planar Y (w*h) + interleaved UV (w*h/2) */
    OG_YUV_YUYV   = 1,  /* Packed 4:2:2 Y0 U0 Y1 V0 (w*h*2) */
    OG_YUV_UYVY   = 2,  /* Packed 4:2:2 U0 Y0 V0 Y1 (w*h*2) */
} og_yuv_fmt_t;

typedef enum {
    OG_GAMMA_SLOG3  = 0,  /* Sony S-Log3 / S-Gamut3.Cine (18% grey = 41.05% IRE) */
    OG_GAMMA_REC709 = 1,  /* ITU-R BT.709 / S-Cinetone (18% grey = 40.9% IRE) */
} og_gamma_t;

typedef struct {
    const uint8_t *y_plane;   /* Y plane (NV12) or packed YUV422 buffer (YUYV/UYVY) */
    const uint8_t *uv_plane;  /* Interleaved UV plane (NV12 only; NULL for packed 4:2:2) */
    uint32_t       width;
    uint32_t       height;
    uint32_t       y_stride;  /* Bytes per row for y_plane */
    uint32_t       uv_stride; /* Bytes per row for uv_plane (NV12 only) */
    og_yuv_fmt_t   fmt;
    og_gamma_t     gamma;
    uint8_t        full_range; /* 1 = 0..255 full-range (Sony S-Log3), 0 = 16..235 video-range */
} og_yuv_frame_t;

typedef struct {
    float ire_pct;        /* Center spot luma in IRE (0..100+) */
    float stops_ev;       /* Center spot stops relative to 18% middle grey */
    float r_lin, g_lin, b_lin;
    float rg_stops;       /* log2(R/G) in stops */
    float bg_stops;       /* log2(B/G) in stops */
    float delta_kelvin;   /* Estimated Kelvin error (+ = too warm / dial K down; - = too cool / dial K up) */
    float delta_gm;       /* Estimated Sony G/M tint shift (+ = magenta cast -> add G; - = green cast -> add M) */
    uint8_t wb_locked;    /* 1 if |delta_kelvin| <= 140 && |delta_gm| <= 1.0 */
    uint8_t clip_pct;     /* % of frame pixels >= 94% IRE (S-Log3) or >= 98% IRE (709) */
} og_telemetry_t;

typedef struct {
    uint32_t flags;       /* Bitmask of OG_SCOPE_* */
    uint8_t  fc_alpha;    /* False color overlay alpha 0..15 (default 11 = ~73%) */
    uint8_t  scope_alpha; /* Scope backdrop alpha 0..15 (default 11) */
} og_scope_cfg_t;

/* Pack 8-bit R,G,B,A into Sony GRM RGBA4444 (R[15:12] G[11:8] B[7:4] A[3:0]). */
static inline uint16_t og_rgba4444(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint16_t)(((r >> 4) << 12) | ((g >> 4) << 8) | ((b >> 4) << 4) | (a >> 4));
}

/* Render enabled overlays into an RGBA4444 OSD framebuffer (fb_w x fb_h).
 * Clears only pixels drawn by active overlays (or sets transparent 0x0000 if clear_first != 0).
 * Writes live exposure & WB telemetry to *out_tel (if non-NULL).
 * Returns 0 on success, <0 on invalid arguments.
 */
int og_scopes_render(
    const og_yuv_frame_t *frame,
    uint16_t             *osd_fb,
    uint32_t              fb_w,
    uint32_t              fb_h,
    const og_scope_cfg_t *cfg,
    int                   clear_first,
    og_telemetry_t       *out_tel
);

/* Decode one row of Sony BIONZ XR 10-bit YC422 comp=5 blocks (40 bytes / 32 pixels)
 * into nb*4 packed UYVY pixels (nb*8 bytes). Returns number of 0xc0 exact-chroma blocks. */
uint32_t og_decode_comp5_row(const uint8_t *row_in, uint32_t nb, uint8_t *out_uyvy);

#ifdef __cplusplus
}
#endif

#endif /* OG_SCOPES_H */
