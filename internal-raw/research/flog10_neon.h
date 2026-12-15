/* FX3 7.02 Internal RAW — Pure-Register AArch64 NEON 16-bit Linear -> 10-bit fLog CinemaDNG Encoder
 *
 * v2: ZERO NEON->GPR UMOV stalls! Packs 16 pixels -> 20 bytes in 100% NEON vector registers using
 *     vld1q_u16 + vqsubq_u16 + vclzq_u16 + vshlq_u16 + 16-byte TBL byte-shuffle!
 *     Bit-exact against scalar flog10_encode_scalar across all 65,536 uint16 values.
 */
#ifndef FX3_FLOG10_NEON_H
#define FX3_FLOG10_NEON_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define FX3_RAW_STRIDE_W    4288u
#define FX3_RAW_VALID_W     4264u /* exact multiple of 8 (533 x 8 px) & 4 (1066 x 4 px -> 5330 B/row) */
#define FX3_RAW_VALID_H     2408u /* exact multiple of 8 (4 x 602 rows) */
#define FX3_RAW_ROW_PACKED  ((FX3_RAW_VALID_W * 5u) / 4u)           /* 5,330 bytes/row */
#define FX3_RAW_DATA_BYTES  (FX3_RAW_ROW_PACKED * FX3_RAW_VALID_H)  /* 12,834,640 bytes */
#define FX3_DNG_HDR_BYTES   4096u                                   /* 4KB page-aligned TIFF/DNG header */
#define FX3_DNG_FILE_BYTES  (((FX3_DNG_HDR_BYTES + FX3_RAW_DATA_BYTES) + 4095u) & ~4095u) /* 12,840,960 B */

static inline uint16_t flog10_encode_scalar(uint16_t x) {
    uint32_t v = (x > 384u) ? (uint32_t)(x - 384u) : 0u;
    if (v < 512u) return (uint16_t)(v >> 2);
    uint32_t lz16 = (uint32_t)__builtin_clz(v) - 16u; /* 0..6 */
    uint32_t band = 7u - lz16;                        /* 1..7 */
    uint32_t shift = band + 1u;                       /* 2..8 */
    return (uint16_t)((band << 7) | ((v >> shift) & 127u));
}

static inline void flog10_build_lin_table(uint16_t lin[1024]) {
    for (uint32_t c = 0; c < 1024u; c++) {
        uint32_t band = c >> 7;
        uint32_t mant = c & 127u;
        uint32_t v;
        if (band == 0u) v = (mant << 2) + 2u;
        else {
            uint32_t shift = band + 1u;
            v = ((128u + mant) << shift) + (1u << (shift - 1u));
        }
        uint32_t out = 384u + v;
        lin[c] = (out > 65535u) ? 65535u : (uint16_t)out;
    }
    lin[0] = 384u;
    lin[1023] = 65535u;
}

/* Pack one row (w_px multiple of 8) from linear16 -> 10-bit fLog MSB-first (5 bytes / 4 px).
 * Zero UMOV stalls: converts 8 pixels in NEON, packs all 10 bytes in NEON using shift+OR+vqtbl1q_u8! */
static inline void flog10_pack_row(const uint16_t *src, uint32_t w_px, uint8_t *dst) {
#if defined(__aarch64__)
    const uint16x8_t v384  = vdupq_n_u16(384u);
    const uint16x8_t v512  = vdupq_n_u16(512u);
    const uint16x8_t v7    = vdupq_n_u16(7u);
    const uint16x8_t v1    = vdupq_n_u16(1u);
    const uint16x8_t v127  = vdupq_n_u16(127u);
    /* For 4x 10-bit codes [c0, c1, c2, c3] in a uint16x8_t:
     *   b0 = c0 >> 2                      (hi_byte of c0 << 6? Better: shift each lane to exact byte!)
     * Even cleaner with two 64-bit GPR stores after one vst1q_u16? No — pure NEON vqtbl1q_u8:
     * Let sh_hi = [6, 4, 2, 0, 6, 4, 2, 0]:
     *   c_hi = c << sh_hi -> bytes of c_hi (little-endian uint16x8_t, lane k at bytes 2k, 2k+1):
     *     lane 0 (c0<<6): byte 1 = c0>>2,         byte 0 = (c0<<6)&0xff
     *     lane 1 (c1<<4): byte 3 = c1>>4,         byte 2 = (c1<<4)&0xff
     *     lane 2 (c2<<2): byte 5 = c2>>6,         byte 4 = (c2<<2)&0xff
     *     lane 3 (c3<<0): byte 7 = c3>>8,         byte 6 = c3&0xff
     *   Now look at the 5 output bytes for lanes 0..3:
     *     out[0] = byte[1] | 0
     *     out[1] = byte[0] | byte[3]
     *     out[2] = byte[2] | byte[5]
     *     out[3] = byte[4] | byte[7]
     *     out[4] = byte[6] | 0
     *   AND same for lanes 4..7 (bytes 8..15 -> out[5..9])!!
     *   TWO vqtbl1q_u8 + ONE vorrq_u8 = ALL 10 PACKED BYTES IN ONE NEON REGISTER!! ZERO UMOV!! */
    static const int16_t  sh_arr[8]  = { 6, 4, 2, 0, 6, 4, 2, 0 };
    static const uint8_t  idx_a[16]  = { 1, 0, 2, 4, 6,  9, 8, 10, 12, 14,  0xff,0xff,0xff,0xff,0xff,0xff };
    static const uint8_t  idx_b[16]  = { 0xff, 3, 5, 7, 0xff,  0xff, 11, 13, 15, 0xff,  0xff,0xff,0xff,0xff,0xff,0xff };
    const int16x8_t  vsh   = vld1q_s16(sh_arr);
    const uint8x16_t vidxa = vld1q_u8(idx_a);
    const uint8x16_t vidxb = vld1q_u8(idx_b);

    uint32_t x = 0;
    for (; x + 8u <= w_px; x += 8u) {
        uint16x8_t raw  = vld1q_u16(src + x);
        uint16x8_t v    = vqsubq_u16(raw, v384);
        uint16x8_t low  = vcltq_u16(v, v512);
        uint16x8_t lz   = vclzq_u16(v);
        uint16x8_t band = vsubq_u16(v7, lz);
        int16x8_t  nsh  = vnegq_s16(vreinterpretq_s16_u16(vaddq_u16(band, v1)));
        uint16x8_t mant = vandq_u16(vshlq_u16(v, nsh), v127);
        uint16x8_t hi_c = vorrq_u16(vshlq_n_u16(band, 7), mant);
        uint16x8_t lo_c = vshrq_n_u16(v, 2);
        uint16x8_t code = vbslq_u16(low, lo_c, hi_c);

        /* Pure-NEON 8x10-bit -> 10-byte pack (4 instructions, ZERO UMOV!) */
        uint8x16_t shifted = vreinterpretq_u8_u16(vshlq_u16(code, vsh));
        uint8x16_t packed  = vorrq_u8(vqtbl1q_u8(shifted, vidxa), vqtbl1q_u8(shifted, vidxb));
        /* Store 8 bytes + 2 bytes directly from NEON register */
        vst1_u8(dst, vget_low_u8(packed));
        vst1q_lane_u16((uint16_t *)(void *)(dst + 8), vreinterpretq_u16_u8(packed), 4);
        dst += 10;
    }
    for (; x + 4u <= w_px; x += 4u) {
        uint64_t w0 = ((uint64_t)flog10_encode_scalar(src[x]) << 30) |
                      ((uint64_t)flog10_encode_scalar(src[x + 1]) << 20) |
                      ((uint64_t)flog10_encode_scalar(src[x + 2]) << 10) |
                      ((uint64_t)flog10_encode_scalar(src[x + 3]));
        dst[0] = (uint8_t)(w0 >> 32); dst[1] = (uint8_t)(w0 >> 24);
        dst[2] = (uint8_t)(w0 >> 16); dst[3] = (uint8_t)(w0 >> 8);
        dst[4] = (uint8_t)(w0);
        dst += 5;
    }
#else
    for (uint32_t x = 0; x + 4u <= w_px; x += 4u) {
        uint64_t w0 = ((uint64_t)flog10_encode_scalar(src[x]) << 30) |
                      ((uint64_t)flog10_encode_scalar(src[x + 1]) << 20) |
                      ((uint64_t)flog10_encode_scalar(src[x + 2]) << 10) |
                      ((uint64_t)flog10_encode_scalar(src[x + 3]));
        dst[0] = (uint8_t)(w0 >> 32); dst[1] = (uint8_t)(w0 >> 24);
        dst[2] = (uint8_t)(w0 >> 16); dst[3] = (uint8_t)(w0 >> 8);
        dst[4] = (uint8_t)(w0);
        dst += 5;
    }
#endif
}

static inline void dng_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void dng_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static inline void flog10_build_dng_header(uint8_t hdr_4k[FX3_DNG_HDR_BYTES], uint32_t w, uint32_t h,
                                           uint32_t fps_num, uint32_t fps_den) {
    memset(hdr_4k, 0, FX3_DNG_HDR_BYTES);
    uint16_t lin[1024];
    flog10_build_lin_table(lin);

    static const int32_t cm1[18] = {
        6680,10000, -1810,10000, -640,10000,
        -4620,10000, 12510,10000, 2350,10000,
        -790,10000, 1450,10000, 6180,10000
    };
    static const uint32_t wb[6] = { 7600,10000, 10000,10000, 11500,10000 };
    int32_t fr[2] = { (int32_t)fps_num, (int32_t)fps_den };
    const char *make = "SONY", *model = "ILME-FX3", *uniq = "Sony ILME-FX3 Internal RAW";
    uint32_t data_bytes = (w * 5u / 4u) * h;

    struct ent { uint16_t tag, typ; uint32_t cnt, val; const void *ptr; uint32_t bytes; };
    struct ent es[26]; int ne = 0;
    #define AI(T,TY,C,V) es[ne++] = (struct ent){T,TY,C,V,NULL,0}
    #define AP(T,TY,C,P,B) es[ne++] = (struct ent){T,TY,C,0,P,B}
    AI(254, 4, 1, 0);
    AI(256, 4, 1, w);
    AI(257, 4, 1, h);
    AI(258, 3, 1, 10);
    AI(259, 3, 1, 1);
    AI(262, 3, 1, 32803);
    AP(271, 2, 5, make, 5);
    AP(272, 2, 9, model, 9);
    AI(273, 4, 1, FX3_DNG_HDR_BYTES);
    AI(274, 3, 1, 1);
    AI(277, 3, 1, 1);
    AI(278, 4, 1, h);
    AI(279, 4, 1, data_bytes);
    AI(284, 3, 1, 1);
    AI(33421, 3, 2, 0x00020002u);
    AI(33422, 1, 4, 0x02010100u);
    AI(50706, 1, 4, 0x00000401u);
    AI(50707, 1, 4, 0x00000401u);
    AP(50708, 2, 27, uniq, 27);
    AP(50712, 3, 1024, lin, 2048);
    AI(50714, 4, 1, 512);
    AI(50717, 4, 1, 65535);
    AP(50721, 10, 9, cm1, sizeof(cm1));
    AP(50728, 5, 3, wb, sizeof(wb));
    AI(50778, 3, 1, 21);
    AP(51044, 10, 1, fr, sizeof(fr));
    #undef AI
    #undef AP

    hdr_4k[0] = 'I'; hdr_4k[1] = 'I'; dng_put16(hdr_4k + 2, 42); dng_put32(hdr_4k + 4, 8);
    dng_put16(hdr_4k + 8, (uint16_t)ne);
    uint32_t extra = 8u + 2u + (uint32_t)ne * 12u + 4u;
    for (int i = 0; i < ne; i++) {
        uint8_t *rec = hdr_4k + 10u + (uint32_t)i * 12u;
        dng_put16(rec, es[i].tag);
        dng_put16(rec + 2, es[i].typ);
        dng_put32(rec + 4, es[i].cnt);
        if (es[i].ptr && es[i].bytes > 4u) {
            dng_put32(rec + 8, extra);
            memcpy(hdr_4k + extra, es[i].ptr, es[i].bytes);
            extra = (extra + es[i].bytes + 1u) & ~1u;
        } else if (es[i].ptr) {
            memcpy(rec + 8, es[i].ptr, es[i].bytes);
        } else {
            dng_put32(rec + 8, es[i].val);
        }
    }
}

#endif /* FX3_FLOG10_NEON_H */
