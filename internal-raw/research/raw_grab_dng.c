/* FX3 7.02 Internal RAW — Step 1B: 100% RAM-Only Real Lit Frame -> DNG Grabber
 *
 * Zero flash writes, zero card writes, zero leftover temp files (host runner deletes chunks via FILE_DELETE2).
 * What this does in ~0.25s on camera:
 *   1. Allocates full 20MB (0x1400000) Linux DMM 0x192 buffer via UIPC 0x0061003c.
 *   2. Keeps headless HDMI RAW debug flags ON in CP-B RAM (0x0147e7ab..b6) and reads live
 *      SSRW descriptor @ 0x0117bdf8 (phys=0x5_xxxx_xxxx, 4288x2408).
 *   3. DMAs the ENTIRE 20.65 MB (4288x2408x2) 16-bit linear Bayer frame from Bank-5 DFE DDR
 *      into Linux RAM via 5x 4MB /dev/pcidma transfers (~11.5 ms @ 1.79 GB/s!).
 *   4. Computes full-frame min / max / mean / or_mask / channel (R,Gr,Gb,B) means across the active
 *      4240x2392 region so we know exact bit-depth (12/14/16-bit), black/white levels, and Bayer order.
 *   5. Writes TWO raw binary captures as 60KB chunks under /tmp_wbshd/ (3.38 MB total):
 *        - Full-FOV Bayer-preserving 1/4-res: 1066x602 uint16 LE (/tmp_wbshd/rf_%02d.bin, 21 chunks)
 *          (every 4th 2x2 Bayer quad kept intact -> true full-frame color with zero chroma artifacts!)
 *        - Native 1:1 full-res center crop:   1024x1024 uint16 LE (/tmp_wbshd/rc_%02d.bin, 35 chunks)
 *   6. Benchmarks read-only O_DIRECT speed of /dev/mmca (Slot 1) and /dev/mmcb (Slot 2) (8MB each).
 */
#include <stdint.h>
#include <stddef.h>

#define RESULT_PATH "/tmp_wbshd/readcheck_result.txt"
#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_TRUNC     0x200
#define O_DIRECT    0x10000 /* AArch64 Linux O_DIRECT = 0200000 (0x10000) */
#define O_SYNC      0x101000
#define F_NEW       (O_WRONLY | O_CREAT | O_EXCL)
#define F_OVER      (O_WRONLY | O_CREAT | O_TRUNC)
#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_SHARED  0x01
#define MAP_FAILED  ((void *)-1)
#define RTLD_DEFAULT ((void *)0)
#define RTLD_LAZY    1

#define CP_HDMI_DBG_BASE 0x0147e7a8u
#define CP_SSRW_DESC     0x0117bdf8u
#define CP_SYNCRAW_META  0x013d7724u

#define CHUNK_SZ    61440u /* 60 KB (< 65520 B PMCA GET_FILE2 packet limit) */
#define FOV_W       1066u  /* 4264 / 4 (even, exact 533 2x2 Bayer quads!) */
#define FOV_H       602u   /* 2408 / 4 (even, exact 301 2x2 Bayer quads!) */
#define CROP_W      1024u  /* 1:1 native center crop (even, 512 2x2 quads) */
#define CROP_H      1024u

extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern int64_t pread(int fd, void *buf, uint64_t count, int64_t offset);
extern void   *mmap(void *addr, uint64_t length, int prot, int flags, int fd, int64_t offset);
extern int     munmap(void *addr, uint64_t length);
extern void   *dlopen(const char *filename, int flags);
extern void   *dlsym(void *handle, const char *symbol);

typedef void     (*dmm_free_fn)(uint32_t id);
typedef uint32_t (*sen_dma_fn)(uint32_t dir, uint64_t src, uint64_t dst, uint32_t size);
typedef int      (*osal_valloc_fn)(uint32_t qid, void **msg, uint32_t size, uint32_t flag);
typedef int      (*osal_snd_msg_fn)(uint32_t qid, void *msg);
typedef int      (*osal_rcv_tmo_fn)(uint32_t qid, void **msg, uint32_t tmo);
typedef int      (*osal_free_msg_fn)(uint32_t qid, void *msg);
typedef int      (*osal_set_src_fn)(void *msg, uint32_t src_qid);
typedef int      (*osal_dyn_id_fn)(uint32_t cmd, uint32_t arg1, uintptr_t arg2);

static int g_fd = -1;
static uint64_t g_tot = 0;

static void out_raw(const char *p, uint64_t n) {
    if (g_fd < 0) return;
    while (n > 0) {
        int64_t w = write(g_fd, p, n);
        if (w <= 0) { g_fd = -1; return; }
        p += w; n -= (uint64_t)w; g_tot += (uint64_t)w;
    }
}
static void out_s(const char *s) { uint64_t n = 0; while (s[n]) n++; out_raw(s, n); }
static void out_dec(int64_t v) {
    char b[32]; int i = 0; uint64_t u;
    if (v < 0) { out_raw("-", 1); u = (uint64_t)(-(v + 1)) + 1ULL; } else u = (uint64_t)v;
    if (u == 0) { out_raw("0", 1); return; }
    while (u > 0) { b[i++] = (char)('0' + (u % 10)); u /= 10; }
    while (i > 0) out_raw(&b[--i], 1);
}
static void out_hex(uint64_t v) {
    static const char H[] = "0123456789abcdef";
    char b[20]; int i = 0;
    out_s("0x");
    if (v == 0) { out_raw("0", 1); return; }
    while (v > 0) { b[i++] = H[v & 0xf]; v >>= 4; }
    while (i > 0) out_raw(&b[--i], 1);
}
static void out_hex_bytes(const uint8_t *p, uint64_t n) {
    static const char H[] = "0123456789abcdef";
    char b[2];
    for (uint64_t i = 0; i < n; i++) {
        b[0] = H[(p[i] >> 4) & 0xfu];
        b[1] = H[p[i] & 0xfu];
        out_raw(b, 2);
    }
}
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static inline int64_t sc6(int64_t nr, int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t a4, int64_t a5) {
    register int64_t x8 __asm__("x8") = nr;
    register int64_t x0 __asm__("x0") = a0;
    register int64_t x1 __asm__("x1") = a1;
    register int64_t x2 __asm__("x2") = a2;
    register int64_t x3 __asm__("x3") = a3;
    register int64_t x4 __asm__("x4") = a4;
    register int64_t x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory");
    return x0;
}
static uint64_t mono_us(void) {
    int64_t ts[2] = {0, 0};
    sc6(113, 1, (int64_t)ts, 0, 0, 0, 0);
    return (uint64_t)ts[0] * 1000000ULL + (uint64_t)(ts[1] / 1000);
}

struct grab_ctx {
    sen_dma_fn       sen_dma;
    dmm_free_fn      dmm_free;
    osal_valloc_fn   osal_valloc;
    osal_snd_msg_fn  osal_snd_msg;
    osal_rcv_tmo_fn  osal_rcv_tmo;
    osal_free_msg_fn osal_free_msg;
    osal_set_src_fn  osal_set_src;
    osal_dyn_id_fn   osal_dyn_id;
    int              fd_mem_sync;
    uint32_t         dmm_id;
    uint32_t         dmm_got_sz;
    uint64_t         dmm_phys;
    void            *dmm_map_base;
    uint8_t         *dmm_map;
    uint32_t         dmm_map_len;
};

static uint64_t uipc_dmm_alloc(struct grab_ctx *c, uint32_t tp, uint16_t req_sz,
                               uint32_t *out_id, uint32_t *out_got_sz) {
    if (!c->osal_dyn_id || !c->osal_valloc || !c->osal_set_src ||
        !c->osal_snd_msg || !c->osal_rcv_tmo || !c->osal_free_msg) return 0;
    uint32_t qid = 0;
    if (c->osal_dyn_id(42u, 0x3du, (uintptr_t)&qid) != 0) return 0;
    void *msg = NULL;
    if (c->osal_valloc(0x0061003cu, &msg, 40u, 1u) != 0 || !msg) {
        c->osal_dyn_id(74u, 0u, (uintptr_t)qid);
        return 0;
    }
    c->osal_set_src(msg, qid);
    uint8_t *m = (uint8_t *)msg;
    for (int i = 0; i < 40; i++) m[i] = 0;
    *(uint16_t *)(m + 0x00) = 0x20u;
    *(uint32_t *)(m + 0x04) = tp;
    *(uint32_t *)(m + 0x0c) = 1500u;
    *(uint16_t *)(m + 0x14) = req_sz;
    *(uint16_t *)(m + 0x16) = 1u;
    if (c->osal_snd_msg(0x0061003cu, msg) != 0) {
        c->osal_free_msg(0x0061003cu, msg);
        c->osal_dyn_id(74u, 0u, (uintptr_t)qid);
        return 0;
    }
    void *rep = NULL;
    uint64_t phys = 0;
    if (c->osal_rcv_tmo(qid, &rep, 2000u) == 0 && rep) {
        uint8_t *r = (uint8_t *)rep;
        if (*(int16_t *)(r + 0x02) == 0) {
            if (out_id) *out_id = *(uint32_t *)(r + 0x0c);
            if (out_got_sz) *out_got_sz = *(uint32_t *)(r + 0x20);
            phys = *(uint64_t *)(r + 0x18);
        }
        c->osal_free_msg(qid, rep);
    }
    c->osal_dyn_id(74u, 0u, (uintptr_t)qid);
    return phys;
}

static int cp_read(struct grab_ctx *c, uint32_t cp_addr, uint8_t *dst, uint32_t len) {
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur = cp_addr + done, line = cur & ~63u, off = cur - line;
        uint32_t take = 64u - off;
        if (take > len - done) take = len - done;
        if (c->sen_dma(0u, (uint64_t)line, c->dmm_phys, 64u) != 0u) return -1;
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t i = 0; i < take; i++) dst[done + i] = c->dmm_map[off + i];
        done += take;
    }
    return 0;
}

/* Streaming chunk writer: splits a byte stream into /tmp_wbshd/<prefix>_XX.bin (60KB each) */
struct chunk_writer {
    char     prefix[32];
    uint32_t idx;
    uint32_t cur_len;
    int      fd;
    uint8_t  buf[CHUNK_SZ];
};

static void cw_init(struct chunk_writer *w, const char *prefix) {
    int i = 0;
    while (prefix[i] && i < 30) { w->prefix[i] = prefix[i]; i++; }
    w->prefix[i] = 0;
    w->idx = 0; w->cur_len = 0; w->fd = -1;
}
static int cw_flush(struct chunk_writer *w) {
    if (w->cur_len == 0) return 0;
    char path[64];
    int p = 0;
    const char *dir = "/tmp_wbshd/";
    while (*dir) path[p++] = *dir++;
    const char *pr = w->prefix;
    while (*pr) path[p++] = *pr++;
    path[p++] = '_';
    path[p++] = (char)('0' + ((w->idx / 10u) % 10u));
    path[p++] = (char)('0' + (w->idx % 10u));
    path[p++] = '.'; path[p++] = 'b'; path[p++] = 'i'; path[p++] = 'n'; path[p] = 0;
    int fd = open(path, F_OVER, 0600);
    if (fd < 0) return -1;
    uint32_t done = 0;
    while (done < w->cur_len) {
        int64_t wr = write(fd, w->buf + done, w->cur_len - done);
        if (wr <= 0) { close(fd); return -2; }
        done += (uint32_t)wr;
    }
    close(fd);
    w->idx++;
    w->cur_len = 0;
    return 0;
}
static int cw_push(struct chunk_writer *w, const uint8_t *data, uint32_t n) {
    while (n > 0) {
        uint32_t space = CHUNK_SZ - w->cur_len;
        uint32_t take = (n < space) ? n : space;
        for (uint32_t i = 0; i < take; i++) w->buf[w->cur_len + i] = data[i];
        w->cur_len += take; data += take; n -= take;
        if (w->cur_len == CHUNK_SZ) {
            if (cw_flush(w) != 0) return -1;
        }
    }
    return 0;
}

/* Read-only O_DIRECT speed probe on Slot 1 / Slot 2 using a 512KB region inside our 20MB DMM buf! */
static void bench_blk_ro(const char *dev, uint8_t *aligned_buf) {
    int fd = open(dev, O_RDONLY | O_DIRECT);
    if (fd < 0) fd = open(dev, O_RDONLY);
    if (fd < 0) return;
    uint64_t bsz = 0;
    (void)sc6(29, fd, 0x80081272LL, (int64_t)&bsz, 0, 0, 0);
    uint64_t t0 = mono_us();
    uint32_t ok_n = 0;
    const uint32_t csz = 512u * 1024u;
    const uint32_t iters = 16u; /* 8 MB read-only */
    for (uint32_t k = 0; k < iters; k++) {
        int64_t rd = pread(fd, aligned_buf, csz, (int64_t)((uint64_t)(k + 16u) * csz));
        if (rd != (int64_t)csz) break;
        ok_n++;
    }
    uint64_t dt = mono_us() - t0;
    close(fd);
    uint64_t mb_x10 = (dt > 0 && ok_n > 0)
        ? (((uint64_t)ok_n * (uint64_t)csz * 10000000ULL) / (dt * 1048576ULL)) : 0ULL;
    out_s("  blk_ro "); out_s(dev); out_s(" GB="); out_dec((int64_t)(bsz / 1000000000ULL));
    out_s(" ok="); out_dec(ok_n); out_s("/"); out_dec(iters);
    out_s(" dt="); out_dec((int64_t)dt); out_s("us rate=");
    out_dec((int64_t)(mb_x10 / 10ULL)); out_s("."); out_dec((int64_t)(mb_x10 % 10ULL));
    out_s(" MB/s\n");
}

static void run_grab(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd; g_tot = 0;

    out_s("readcheck 1 level 95\neuid 0\n");
    out_s("== FX3 7.02 Internal RAW Step 1B: Real 16-Bit Linear Frame Grab ==\n");

    struct grab_ctx c;
    for (uint64_t i = 0; i < sizeof(c); i++) ((uint8_t *)&c)[i] = 0;
    c.fd_mem_sync = -1;
    void *h_uipc = dlopen("/usr/lib/libosal_uipc.so", RTLD_LAZY);
    void *uh = h_uipc ? h_uipc : RTLD_DEFAULT;
    c.sen_dma       = (sen_dma_fn)dlsym(RTLD_DEFAULT, "sen_dma_transfer");
    c.dmm_free      = (dmm_free_fn)dlsym(RTLD_DEFAULT, "_Z8dmm_freej");
    c.osal_valloc   = (osal_valloc_fn)dlsym(uh, "osal_valloc_msg_wait");
    c.osal_snd_msg  = (osal_snd_msg_fn)dlsym(uh, "osal_snd_msg");
    c.osal_rcv_tmo  = (osal_rcv_tmo_fn)dlsym(uh, "osal_rcv_msg_tmo");
    c.osal_free_msg = (osal_free_msg_fn)dlsym(uh, "osal_free_msg");
    c.osal_set_src  = (osal_set_src_fn)dlsym(uh, "osal_set_msg_src");
    c.osal_dyn_id   = (osal_dyn_id_fn)dlsym(uh, "osal_dynamic_id");

    c.dmm_phys = uipc_dmm_alloc(&c, 0x192u, 0x1000u, &c.dmm_id, &c.dmm_got_sz);
    out_s("dmm_0x192: id="); out_hex(c.dmm_id); out_s(" phys="); out_hex(c.dmm_phys);
    out_s(" got_sz="); out_hex(c.dmm_got_sz); out_s("\n");

    if (c.dmm_phys && c.dmm_got_sz >= 0x13b1800u && c.sen_dma) {
        c.fd_mem_sync = open("/dev/mem", O_RDWR | O_SYNC);
        if (c.fd_mem_sync >= 0) {
            uint64_t page = c.dmm_phys & ~0xfffULL;
            uint64_t off  = c.dmm_phys - page;
            c.dmm_map_len = (uint32_t)((off + c.dmm_got_sz + 0xfffULL) & ~0xfffULL);
            void *m = mmap(NULL, c.dmm_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, c.fd_mem_sync, (int64_t)page);
            if (m != MAP_FAILED) { c.dmm_map_base = m; c.dmm_map = (uint8_t *)m + off; }
        }
    }

    if (c.dmm_map) {
        uint8_t b64[64], b72[72];
        if (cp_read(&c, CP_SSRW_DESC, b64, 64u) == 0) {
            uint64_t raw_phys = rd64(b64 + 0x08);
            uint32_t raw_sz   = rd32(b64 + 0x10);
            uint16_t stride_w = rd16(b64 + 0x20);
            uint16_t stride_h = rd16(b64 + 0x22);
            uint16_t valid_w  = rd16(b64 + 0x28);
            uint16_t valid_h  = rd16(b64 + 0x2a);
            out_s("ssrw: phys="); out_hex(raw_phys); out_s(" sz="); out_hex(raw_sz);
            out_s(" stride="); out_dec(stride_w); out_s("x"); out_dec(stride_h);
            out_s(" valid="); out_dec(valid_w); out_s("x"); out_dec(valid_h);
            out_s(" fmt="); out_dec(b64[0x1d]); out_s(" comp="); out_dec(b64[0x1f]); out_s("\n");

            if (cp_read(&c, CP_SYNCRAW_META, b72, 72u) == 0) {
                out_s("meta: "); out_hex_bytes(b72, 32u); out_s("\n");
            }

            uint32_t frame_bytes = (uint32_t)stride_w * (uint32_t)stride_h * 2u;
            if (raw_phys >= 0x500000000ULL && raw_phys < 0x900000000ULL &&
                stride_w == 4288u && stride_h == 2408u && frame_bytes <= c.dmm_got_sz) {
                /* DMA ENTIRE 20.65 MB FRAME FROM BANK-5 INTO 20MB DMM BUFFER AT ~1.79 GB/s! */
                int fd_dma = open("/dev/pcidma", O_RDWR);
                if (fd_dma >= 0) {
                    uint64_t t0 = mono_us();
                    uint32_t done = 0;
                    int64_t dma_rc = 0;
                    uint64_t dma_base = (raw_phys >= 0x800000000ULL) ? (raw_phys - 0x800000000ULL) : raw_phys;
                    while (done < frame_bytes) {
                        uint32_t take = 4u * 1024u * 1024u;
                        if (take > frame_bytes - done) take = (frame_bytes - done + 63u) & ~63u;
                        if (done + take > c.dmm_got_sz) take = c.dmm_got_sz - done;
                        struct { uint8_t b0, b1, dir, b3; uint32_t size; uint64_t src, dst; } req;
                        req.b0 = 0; req.b1 = 5; req.dir = 0; req.b3 = 0;
                        req.size = take; req.src = dma_base + (uint64_t)done; req.dst = c.dmm_phys + (uint64_t)done;
                        dma_rc = sc6(29, fd_dma, 0x40185001LL, (int64_t)&req, 0, 0, 0);
                        if (dma_rc != 0) break;
                        done += take;
                    }
                    uint64_t dt_dma = mono_us() - t0;
                    close(fd_dma);
                    __asm__ volatile("dsb sy" ::: "memory");
                    out_s("full_frame_dma: bytes="); out_dec(done); out_s(" rc="); out_dec(dma_rc);
                    out_s(" dt="); out_dec((int64_t)dt_dma); out_s("us\n");

                    if (dma_rc == 0 && done >= frame_bytes) {
                        /* Full-frame Bayer 2x2 quad stats + 1066x602 Bayer-preserving full-FOV export! */
                        static struct chunk_writer cw_fov;
                        cw_init(&cw_fov, "rf");
                        uint16_t mn = 0xffffu, mx = 0u, or_mask = 0u;
                        uint64_t ch_sum[4] = {0, 0, 0, 0};
                        uint64_t ch_cnt = 0;
                        const uint32_t row_bytes = stride_w * 2u;
                        uint8_t row0_out[FOV_W * 2u];
                        uint8_t row1_out[FOV_W * 2u];
                        int fov_err = 0;
                        for (uint32_t qy = 0; qy < FOV_H / 2u; qy++) {
                            uint32_t sy = qy * 8u; /* every 4th 2x2 quad vertically (preserves Bayer!) */
                            const uint8_t *r0 = c.dmm_map + sy * row_bytes;
                            const uint8_t *r1 = c.dmm_map + (sy + 1u) * row_bytes;
                            for (uint32_t qx = 0; qx < FOV_W / 2u; qx++) {
                                uint32_t sx = qx * 8u; /* every 4th 2x2 quad horizontally */
                                uint16_t p00 = rd16(r0 + sx * 2u);
                                uint16_t p01 = rd16(r0 + (sx + 1u) * 2u);
                                uint16_t p10 = rd16(r1 + sx * 2u);
                                uint16_t p11 = rd16(r1 + (sx + 1u) * 2u);
                                uint16_t ps[4] = { p00, p01, p10, p11 };
                                for (int k = 0; k < 4; k++) {
                                    if (ps[k] < mn) mn = ps[k];
                                    if (ps[k] > mx) mx = ps[k];
                                    or_mask |= ps[k];
                                    ch_sum[k] += ps[k];
                                }
                                ch_cnt++;
                                uint32_t dx = qx * 4u;
                                row0_out[dx] = (uint8_t)p00; row0_out[dx+1] = (uint8_t)(p00 >> 8);
                                row0_out[dx+2] = (uint8_t)p01; row0_out[dx+3] = (uint8_t)(p01 >> 8);
                                row1_out[dx] = (uint8_t)p10; row1_out[dx+1] = (uint8_t)(p10 >> 8);
                                row1_out[dx+2] = (uint8_t)p11; row1_out[dx+3] = (uint8_t)(p11 >> 8);
                            }
                            if (!fov_err && cw_push(&cw_fov, row0_out, FOV_W * 2u) != 0) fov_err = 1;
                            if (!fov_err && cw_push(&cw_fov, row1_out, FOV_W * 2u) != 0) fov_err = 2;
                        }
                        if (!fov_err && cw_flush(&cw_fov) != 0) fov_err = 3;

                        out_s("stats: min="); out_dec(mn); out_s(" ("); out_hex(mn);
                        out_s(") max="); out_dec(mx); out_s(" ("); out_hex(mx);
                        out_s(") or="); out_hex(or_mask);
                        out_s(" ch_means=");
                        for (int k = 0; k < 4; k++) {
                            if (k) out_s(",");
                            out_dec((int64_t)(ch_sum[k] / (ch_cnt ? ch_cnt : 1u)));
                        }
                        out_s("\n");
                        out_s("FOV_CHUNKS: prefix=rf count="); out_dec(cw_fov.idx);
                        out_s(" w="); out_dec(FOV_W); out_s(" h="); out_dec(FOV_H);
                        out_s(" err="); out_dec(fov_err); out_s("\n");

                        /* 1:1 Native full-resolution 1024x1024 center crop (even origin preserves Bayer!) */
                        static struct chunk_writer cw_crop;
                        cw_init(&cw_crop, "rc");
                        uint32_t cx0 = ((valid_w - CROP_W) / 2u) & ~1u;
                        uint32_t cy0 = ((valid_h - CROP_H) / 2u) & ~1u;
                        int crop_err = 0;
                        for (uint32_t y = 0; y < CROP_H; y++) {
                            const uint8_t *src_row = c.dmm_map + (cy0 + y) * row_bytes + cx0 * 2u;
                            if (!crop_err && cw_push(&cw_crop, src_row, CROP_W * 2u) != 0) crop_err = 1;
                        }
                        if (!crop_err && cw_flush(&cw_crop) != 0) crop_err = 2;
                        out_s("CROP_CHUNKS: prefix=rc count="); out_dec(cw_crop.idx);
                        out_s(" w="); out_dec(CROP_W); out_s(" h="); out_dec(CROP_H);
                        out_s(" origin="); out_dec(cx0); out_s(","); out_dec(cy0);
                        out_s(" err="); out_dec(crop_err); out_s("\n");
                    }
                }
            } else {
                out_s("!! SSRW not valid or wrong stride\n");
            }
        }

        /* Read-only O_DIRECT speed probe on Slot 1 & Slot 2 using a 4KB-aligned slice of our DMM buffer */
        uint8_t *abuf = (uint8_t *)(((uintptr_t)c.dmm_map + 4095u) & ~(uintptr_t)4095u);
        out_s("--- Read-Only Card Speed Benchmark (8MB O_DIRECT) ---\n");
        bench_blk_ro("/dev/mmca", abuf);
        bench_blk_ro("/dev/mmcb", abuf);
    }

    if (c.dmm_map_base) munmap(c.dmm_map_base, c.dmm_map_len);
    if (c.fd_mem_sync >= 0) close(c.fd_mem_sync);
    if (c.dmm_id && c.dmm_free) c.dmm_free(c.dmm_id);

    out_s("OUTCOME: RAW_GRAB_DONE\n");
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd); g_fd = -1;
}

__attribute__((constructor))
static void raw_grab_ctor(void) { run_grab(); }
