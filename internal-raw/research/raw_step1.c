/* FX3 7.02 Internal RAW — Step 1A (100% RAM-ONLY, ZERO FLASH WRITES, REVERSIBLE ON POWER-OFF)
 *
 * What this does in < 0.6s:
 *   1. Queries Linux DMM 0x192 via UIPC (0x0061003c) to report exact `got_sz` (actual block size),
 *      and benchmarks /dev/pcidma Bank-8 -> Bank-4 up to min(got_sz, 1MB) chunks!
 *   2. Snapshots BEFORE state of Sony CP-B HDMI debug flags (0x0147e7a8..bf), hardware HPD
 *      (0x013f7dc8), cached EDID RAW caps (0x011981b8+144..159), and SyncRawOut
 *      (0x013d771c enable, 0x0117bdf8 64B SSRW descriptor, 0x013d7724 72B metadata).
 *   3. Sets Sony's built-in headless HDMI RAW debug flags in CP-B RAM (non-persistent!):
 *        0x0147e7ab is_dbg_EDID_enable       = 1
 *        0x0147e7ad dbg_4K_60_Forced_enable  = 1
 *        0x0147e7ae dbg_bt2020_force_enable  = 1
 *        0x0147e7af dbg_supportgamma_hlg     = 1
 *        0x0147e7b0 dbg_enable_scramble      = 1
 *        0x0147e7b1 dbg_support_raw          = 1
 *        0x0147e7b2 dbg_support_uhd          = 1
 *        0x0147e7b3 dbg_all_res_force_enable = 0  (MUST be 0 so dbg_support_raw branch executes!)
 *        0x0147e7b4 dummyHPD                 = 1
 *        0x0147e7b5 dummyRSEN                = 1
 *   4. Waits 350ms and reads AFTER state of all HDMI + SyncRawOut / SSRW registers.
 *   5. If SSRW (0x0117bdf8) already has a valid Bank-8 physical address & size, DMA-samples
 *      4 stripes (+0, +1/4, +1/2, +3/4) to fingerprint pixel bit depth, packing, compression,
 *      and prints first 64 raw bytes. Also inspects /proc/mounts, /proc/meminfo, and block devs.
 */
#include <stdint.h>
#include <stddef.h>

#define RESULT_PATH "/tmp_wbshd/readcheck_result.txt"
#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_SYNC      0x101000
#define F_NEW       (O_WRONLY | O_CREAT | O_EXCL)
#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_SHARED  0x01
#define MAP_FAILED  ((void *)-1)
#define RTLD_DEFAULT ((void *)0)
#define RTLD_LAZY    1

/* CP-B verified addresses (FX3 Ver. 7.02 cpapp-b.bin) */
#define CP_HDMI_DBG_LINE    0x0147e780u /* 64B cacheline covering 0x0147e780..0x0147e7bf */
#define CP_HDMI_DBG_BASE    0x0147e7a8u /* +3=is_dbg_EDID .. +13=dummyRSEN */
#define CP_HDMI_HPD_HW      0x013f7dc8u /* +0=hw_hpd, +4=hpd_mask */
#define CP_HDMI_EDID_RAW    0x01198248u /* 0x011981b8 + 144: [4..6] = edid[148..150] RAW caps */
#define CP_SYNCRAW_EN       0x013d771cu /* 0=off, 1=armed, 2=streaming */
#define CP_SYNCRAW_META     0x013d7724u /* 72B per-frame RAW metadata */
#define CP_SSRW_DESC        0x0117bdf8u /* 64B live [RAWPin] SSRW frame descriptor */

extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern void   *mmap(void *addr, uint64_t length, int prot, int flags, int fd, int64_t offset);
extern int     munmap(void *addr, uint64_t length);
extern int     usleep(uint32_t usec);
extern void   *dlopen(const char *filename, int flags);
extern void   *dlsym(void *handle, const char *symbol);

typedef uint64_t (*dmm_alloc_fn)(uint32_t size, uint32_t *out_id);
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
static inline uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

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
    sc6(113, 1, (int64_t)ts, 0, 0, 0, 0); /* NR_clock_gettime(CLOCK_MONOTONIC) */
    return (uint64_t)ts[0] * 1000000ULL + (uint64_t)(ts[1] / 1000);
}

static void dump_file(const char *label, const char *path, uint64_t cap) {
    out_s("--- "); out_s(label); out_s(" ---\n");
    int fd = open(path, O_RDONLY);
    if (fd < 0) { out_s("(not found)\n"); return; }
    char buf[512]; uint64_t got = 0;
    while (got < cap) {
        uint64_t want = cap - got;
        if (want > sizeof(buf)) want = sizeof(buf);
        int64_t n = read(fd, buf, want);
        if (n <= 0) break;
        out_raw(buf, (uint64_t)n);
        got += (uint64_t)n;
    }
    close(fd);
    out_s("\n");
}

struct raw_ctx {
    sen_dma_fn       sen_dma;
    dmm_alloc_fn     dmm_alloc;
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

/* Direct UIPC alloc on Linux DMM 0x0061003c returning ACTUAL got_sz! */
static uint64_t raw_dmm_alloc_uipc(struct raw_ctx *c, uint32_t tp, uint16_t req_sz,
                                   uint32_t *out_id, uint32_t *out_got_sz, int16_t *out_st) {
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
    *(uint32_t *)(m + 0x0c) = 1500u; /* short 1.5s timeout so we never hit PMCA's 5s USB cap */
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
        int16_t st = *(int16_t *)(r + 0x02);
        uint32_t gsz = *(uint32_t *)(r + 0x20);
        if (out_st) *out_st = st;
        if (out_got_sz) *out_got_sz = gsz;
        if (st == 0) {
            if (out_id) *out_id = *(uint32_t *)(r + 0x0c);
            phys = *(uint64_t *)(r + 0x18);
        }
        c->osal_free_msg(qid, rep);
    }
    c->osal_dyn_id(74u, 0u, (uintptr_t)qid);
    return phys;
}

static int cp_read(struct raw_ctx *c, uint32_t cp_addr, uint8_t *dst, uint32_t len) {
    if (!c->dmm_map || !c->sen_dma) return -1;
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur  = cp_addr + done;
        uint32_t line = cur & ~63u;
        uint32_t off  = cur - line;
        uint32_t take = 64u - off;
        if (take > len - done) take = len - done;
        if (c->sen_dma(0u, (uint64_t)line, c->dmm_phys, 64u) != 0u) return -2;
        __asm__ volatile("dsb sy" ::: "memory");
        for (uint32_t i = 0; i < take; i++) dst[done + i] = c->dmm_map[off + i];
        done += take;
    }
    return 0;
}

/* Read-modify-write a 64B cacheline in CP-B RAM (dir=1 flushes/invalidates CP-B cache via sen_dma_transfer) */
static int cp_rmw_bytes(struct raw_ctx *c, uint32_t cp_addr, const uint8_t *src, uint32_t len) {
    if (!c->dmm_map || !c->sen_dma || len == 0 || len > 64u) return -1;
    uint32_t line = cp_addr & ~63u;
    uint32_t off  = cp_addr - line;
    if (off + len > 64u) return -2;
    if (c->sen_dma(0u, (uint64_t)line, c->dmm_phys, 64u) != 0u) return -3;
    __asm__ volatile("dsb sy" ::: "memory");
    for (uint32_t i = 0; i < len; i++) c->dmm_map[off + i] = src[i];
    __asm__ volatile("dsb sy" ::: "memory");
    if (c->sen_dma(1u, c->dmm_phys, (uint64_t)line, 64u) != 0u) return -4;
    return 0;
}

struct ssrw_info {
    uint32_t enable;
    uint32_t unit_type;
    uint32_t unit_hdl;
    uint64_t phys;
    uint32_t size;
    uint8_t  valid, fmt, unk30, comp;
    uint16_t dims[10]; /* +0x20..+0x33 */
};

static void dump_state(struct raw_ctx *c, const char *tag, struct ssrw_info *out_ssrw) {
    uint8_t b24[24], b8[8], b16[16], b64[64], b72[72];
    out_s("--- STATE: "); out_s(tag); out_s(" ---\n");
    if (cp_read(c, CP_HDMI_DBG_BASE, b24, 24u) == 0) {
        out_s("  hdmi_dbg @0x147e7a8: "); out_hex_bytes(b24, 24u); out_s("\n");
        out_s("    is_dbg_EDID="); out_dec(b24[3]);
        out_s(" 4k60="); out_dec(b24[5]);
        out_s(" bt2020="); out_dec(b24[6]);
        out_s(" hlg="); out_dec(b24[7]);
        out_s(" scram="); out_dec(b24[8]);
        out_s(" raw="); out_dec(b24[9]);
        out_s(" uhd="); out_dec(b24[10]);
        out_s(" allres="); out_dec(b24[11]);
        out_s(" dummyHPD="); out_dec(b24[12]);
        out_s(" dummyRSEN="); out_dec(b24[13]);
        out_s(" dummySCDC="); out_dec(b24[14]);
        out_s("\n");
    }
    if (cp_read(c, CP_HDMI_HPD_HW, b8, 8u) == 0) {
        out_s("  hpd_hw @0x13f7dc8: state="); out_hex(rd32(b8));
        out_s(" mask="); out_hex(rd32(b8 + 4)); out_s("\n");
    }
    if (cp_read(c, CP_HDMI_EDID_RAW, b16, 16u) == 0) {
        out_s("  edid[144..159] @0x1198248: "); out_hex_bytes(b16, 16u);
        out_s(" (raw_caps="); out_dec(b16[4]); out_s(","); out_dec(b16[5]); out_s(","); out_dec(b16[6]); out_s(")\n");
    }
    uint32_t en = 0;
    if (cp_read(c, CP_SYNCRAW_EN, b8, 8u) == 0) {
        en = rd32(b8);
        out_s("  syncraw_en @0x13d771c="); out_dec(en);
        out_s(" w1="); out_hex(rd32(b8 + 4)); out_s("\n");
    }
    if (cp_read(c, CP_SSRW_DESC, b64, 64u) == 0) {
        uint32_t ut  = rd32(b64 + 0x00);
        uint32_t hdl = rd32(b64 + 0x04);
        uint64_t ph  = rd64(b64 + 0x08);
        uint32_t sz  = rd32(b64 + 0x10);
        out_s("  ssrw @0x117bdf8: type="); out_hex(ut); out_s(" hdl="); out_hex(hdl);
        out_s(" phys="); out_hex(ph); out_s(" sz="); out_hex(sz);
        out_s(" ("); out_dec((int64_t)(sz / 1024u)); out_s("KB)\n");
        out_s("    flags: valid="); out_dec(b64[0x1c]);
        out_s(" fmt="); out_dec(b64[0x1d]);
        out_s(" b30="); out_dec(b64[0x1e]);
        out_s(" comp="); out_dec(b64[0x1f]);
        out_s(" b52="); out_dec(b64[0x34]); out_s("\n");
        out_s("    dims[0..9]:");
        for (int i = 0; i < 10; i++) {
            out_s(" "); out_dec(rd16(b64 + 0x20 + i * 2));
        }
        out_s("\n");
        if (out_ssrw) {
            out_ssrw->enable = en;
            out_ssrw->unit_type = ut;
            out_ssrw->unit_hdl = hdl;
            out_ssrw->phys = ph;
            out_ssrw->size = sz;
            out_ssrw->valid = b64[0x1c];
            out_ssrw->fmt   = b64[0x1d];
            out_ssrw->unk30 = b64[0x1e];
            out_ssrw->comp  = b64[0x1f];
            for (int i = 0; i < 10; i++) out_ssrw->dims[i] = rd16(b64 + 0x20 + i * 2);
        }
    }
    if (cp_read(c, CP_SYNCRAW_META, b72, 72u) == 0) {
        int nz = 0;
        for (int i = 0; i < 72; i++) if (b72[i]) nz++;
        out_s("  syncraw_meta @0x13d7724 nz="); out_dec(nz); out_s("/72: ");
        out_hex_bytes(b72, 32u); out_s("\n");
    }
}

static void run_step1(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd;
    g_tot = 0;

    out_s("readcheck 1 level 95\neuid 0\n");
    out_s("== FX3 7.02 Internal RAW Step 1A (RAM-only Headless HDMI RAW + SSRW + Big-DMA Probe) ==\n");

    struct raw_ctx c;
    for (uint64_t i = 0; i < sizeof(c); i++) ((uint8_t *)&c)[i] = 0;
    c.fd_mem_sync = -1;
    void *h_uipc = dlopen("/usr/lib/libosal_uipc.so", RTLD_LAZY);
    void *uh = h_uipc ? h_uipc : RTLD_DEFAULT;
    c.sen_dma       = (sen_dma_fn)dlsym(RTLD_DEFAULT, "sen_dma_transfer");
    c.dmm_alloc     = (dmm_alloc_fn)dlsym(RTLD_DEFAULT, "_Z9dmm_allocjPj");
    c.dmm_free      = (dmm_free_fn)dlsym(RTLD_DEFAULT, "_Z8dmm_freej");
    c.osal_valloc   = (osal_valloc_fn)dlsym(uh, "osal_valloc_msg_wait");
    c.osal_snd_msg  = (osal_snd_msg_fn)dlsym(uh, "osal_snd_msg");
    c.osal_rcv_tmo  = (osal_rcv_tmo_fn)dlsym(uh, "osal_rcv_msg_tmo");
    c.osal_free_msg = (osal_free_msg_fn)dlsym(uh, "osal_free_msg");
    c.osal_set_src  = (osal_set_src_fn)dlsym(uh, "osal_set_msg_src");
    c.osal_dyn_id   = (osal_dyn_id_fn)dlsym(uh, "osal_dynamic_id");

    /* Stage 1: Alloc 0x192 via direct UIPC so we see exact got_sz! Fallback to dmm_alloc(0x8000). */
    int16_t st = -999;
    uint32_t gsz = 0;
    c.dmm_phys = raw_dmm_alloc_uipc(&c, 0x192u, 0x1000u, &c.dmm_id, &gsz, &st);
    out_s("uipc_dmm_0x192: st="); out_dec(st); out_s(" id="); out_hex(c.dmm_id);
    out_s(" phys="); out_hex(c.dmm_phys); out_s(" got_sz="); out_hex(gsz);
    out_s(" ("); out_dec((int64_t)(gsz / 1024u)); out_s("KB)\n");
    if (!c.dmm_phys && c.dmm_alloc) {
        c.dmm_phys = c.dmm_alloc(0x8000u, &c.dmm_id);
        gsz = c.dmm_phys ? 0x8000u : 0u;
        out_s("fallback_dmm_0x192: id="); out_hex(c.dmm_id); out_s(" phys="); out_hex(c.dmm_phys); out_s("\n");
    }
    c.dmm_got_sz = gsz;

    if (c.dmm_phys) {
        c.fd_mem_sync = open("/dev/mem", O_RDWR | O_SYNC);
        uint32_t map_want = (gsz > 0x10000u) ? 0x10000u : (gsz ? gsz : 0x1000u);
        if (c.fd_mem_sync >= 0) {
            uint64_t page = c.dmm_phys & ~0xfffULL;
            uint64_t off  = c.dmm_phys - page;
            c.dmm_map_len = (uint32_t)((off + map_want + 0xfffULL) & ~0xfffULL);
            void *m = mmap(NULL, c.dmm_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, c.fd_mem_sync, (int64_t)page);
            if (m != MAP_FAILED) { c.dmm_map_base = m; c.dmm_map = (uint8_t *)m + off; }
        }
    }

    /* Stage 1b: If got_sz >= 64KB, benchmark /dev/pcidma at 64KB / 256KB / 1MB (8MB total each)! */
    if (c.dmm_phys && c.dmm_got_sz >= 0x10000u) {
        int fd_dma = open("/dev/pcidma", O_RDWR);
        if (fd_dma >= 0) {
            out_s("--- Big-Chunk /dev/pcidma Benchmark ---\n");
            static const uint32_t bchunks[4] = { 0x10000u, 0x40000u, 0x100000u, 0x400000u };
            for (int ci = 0; ci < 4; ci++) {
                uint32_t csz = bchunks[ci];
                if (csz > c.dmm_got_sz) continue;
                uint32_t iters = (8u * 1024u * 1024u) / csz;
                if (iters < 2u) iters = 2u;
                struct { uint8_t b0, b1, dir, b3; uint32_t size; uint64_t src, dst; } req;
                req.b0 = 0; req.b1 = 5; req.dir = 0; req.b3 = 0;
                req.size = csz; req.src = 0x2e800000ULL; req.dst = c.dmm_phys;
                uint64_t t0 = mono_us();
                uint32_t ok_n = 0;
                int64_t lrc = 0;
                for (uint32_t k = 0; k < iters; k++) {
                    lrc = sc6(29, fd_dma, 0x40185001LL, (int64_t)&req, 0, 0, 0);
                    if (lrc != 0) break;
                    ok_n++;
                }
                uint64_t dt = mono_us() - t0;
                uint64_t mb_x10 = (dt > 0 && ok_n > 0)
                    ? (((uint64_t)ok_n * (uint64_t)csz * 10000000ULL) / (dt * 1048576ULL)) : 0ULL;
                out_s("  pcidma chunk="); out_dec(csz / 1024u); out_s("KB ok="); out_dec(ok_n);
                out_s("/"); out_dec(iters); out_s(" rc="); out_dec(lrc);
                out_s(" dt="); out_dec((int64_t)dt); out_s("us rate=");
                out_dec((int64_t)(mb_x10 / 10ULL)); out_s("."); out_dec((int64_t)(mb_x10 % 10ULL));
                out_s(" MB/s\n");
            }
            close(fd_dma);
        }
    }

    if (c.dmm_map && c.sen_dma) {
        /* Stage 2: Snapshot BEFORE */
        struct ssrw_info s_before, s_after;
        for (uint64_t i = 0; i < sizeof(s_before); i++) { ((uint8_t *)&s_before)[i] = 0; ((uint8_t *)&s_after)[i] = 0; }
        dump_state(&c, "BEFORE", &s_before);

        /* Stage 3: Set headless HDMI RAW debug flags in CP-B RAM (non-persistent!) */
        uint8_t cur_dbg[16];
        if (cp_read(&c, CP_HDMI_DBG_BASE, cur_dbg, 16u) == 0) {
            /* Only touch offsets +3..+13 (0x0147e7ab..0x0147e7b5), preserve +0..+2 and +4(audiomode) */
            cur_dbg[3]  = 1u; /* is_dbg_EDID_enable */
            cur_dbg[5]  = 1u; /* dbg_4K_60_Forced_enable */
            cur_dbg[6]  = 1u; /* dbg_bt2020_force_enable */
            cur_dbg[7]  = 1u; /* dbg_supportgamma_hlg_enable */
            cur_dbg[8]  = 1u; /* dbg_enable_scramble */
            cur_dbg[9]  = 1u; /* dbg_support_raw */
            cur_dbg[10] = 1u; /* dbg_support_uhd */
            cur_dbg[11] = 0u; /* dbg_all_res_force_enable = 0 so dbg_support_raw runs! */
            cur_dbg[12] = 1u; /* dummyHPD */
            cur_dbg[13] = 1u; /* dummyRSEN */
            cur_dbg[14] = 1u; /* dummySCDC (HDMI 2.0 4K scrambling) */
            int wrc = cp_rmw_bytes(&c, CP_HDMI_DBG_BASE, cur_dbg, 16u);
            out_s("write_hdmi_dbg rc="); out_dec(wrc); out_s("\n");
        }

        usleep(350000u); /* 350ms for CP-B HDMI poll/HPD task to react */
        dump_state(&c, "AFTER_350MS", &s_after);

        /* Stage 4: If SSRW has a live RAW frame (Bank-5 DFE DDR 0x5_xxxx_xxxx OR Bank-8 0x8_xxxx_xxxx),
         * test /dev/pcidma + sen_dma and sample 8 stripes across the full buffer! */
        uint64_t raw_phys = s_after.phys;
        uint32_t raw_sz   = s_after.size;
        if (raw_phys >= 0x500000000ULL && raw_phys < 0x900000000ULL && raw_sz >= 0x10000u) {
            out_s("--- LIVE SSRW RAW FRAME SAMPLE (phys="); out_hex(raw_phys);
            out_s(" sz="); out_hex(raw_sz); out_s(") ---\n");
            /* First test sen_dma(0, raw_phys, dmm_phys, 64) and raw /dev/pcidma(src=raw_phys) */
            for (int i = 0; i < 64; i++) c.dmm_map[i] = 0xa5u;
            __asm__ volatile("dsb sy" ::: "memory");
            uint32_t sd_rc = c.sen_dma(0u, raw_phys, c.dmm_phys, 64u);
            __asm__ volatile("dsb sy" ::: "memory");
            out_s("  probe sen_dma(phys): rc="); out_dec(sd_rc); out_s(" hex16="); out_hex_bytes(c.dmm_map, 16u); out_s("\n");

            int fd_dma = open("/dev/pcidma", O_RDWR);
            if (fd_dma >= 0) {
                uint64_t dma_base = (raw_phys >= 0x800000000ULL) ? (raw_phys - 0x800000000ULL) : raw_phys;
                uint32_t ssz = (c.dmm_map_len >= 0x4000u) ? 0x4000u : 0x1000u;
                static const uint32_t mb_offs[8] = {
                    0u, 2u*1048576u, 4u*1048576u, 8u*1048576u,
                    12u*1048576u, 15u*1048576u + 524288u, 20u*1048576u + 655360u, 24u*1048576u
                };
                for (int si = 0; si < 8; si++) {
                    uint32_t off = mb_offs[si];
                    if (off + ssz > raw_sz) continue;
                    for (uint32_t j = 0; j < 64u; j++) c.dmm_map[j] = 0x5au;
                    __asm__ volatile("dsb sy" ::: "memory");
                    struct { uint8_t b0, b1, dir, b3; uint32_t size; uint64_t src, dst; } req;
                    req.b0 = 0; req.b1 = 5; req.dir = 0; req.b3 = 0;
                    req.size = ssz; req.src = dma_base + (uint64_t)off; req.dst = c.dmm_phys;
                    int64_t rc = sc6(29, fd_dma, 0x40185001LL, (int64_t)&req, 0, 0, 0);
                    __asm__ volatile("dsb sy" ::: "memory");
                    uint32_t nz = 0; uint16_t mn = 0xffffu, mx = 0u, or_mask = 0u;
                    uint64_t sum = 0;
                    for (uint32_t j = 0; j + 1 < ssz; j += 2) {
                        uint16_t v = rd16(c.dmm_map + j);
                        if (v) nz++;
                        if (v < mn) mn = v;
                        if (v > mx) mx = v;
                        or_mask |= v;
                        sum += v;
                    }
                    out_s("  stripe["); out_dec(si); out_s("] +"); out_hex(off);
                    out_s(" rc="); out_dec(rc);
                    out_s(" nz16="); out_dec(nz); out_s("/"); out_dec(ssz / 2u);
                    out_s(" min="); out_hex(mn); out_s(" max="); out_hex(mx);
                    out_s(" mean="); out_dec((int64_t)(sum / (ssz / 2u)));
                    out_s(" or="); out_hex(or_mask); out_s("\n");
                    if (si == 0 || si == 3) {
                        out_s("    hex64: "); out_hex_bytes(c.dmm_map, 64u); out_s("\n");
                    }
                }
                close(fd_dma);
            }
        }

        /* Stage 4b: Scan CP_DMM_G_UNITS (0x013f8b30) for ALL Bank-5 (0x5_xxxx_xxxx) & key=0x43e units! */
        out_s("--- CP DMM Bank-5 / key=0x43e Units ---\n");
        uint8_t urec[0x50];
        uint32_t found5 = 0;
        for (uint32_t ui = 0; ui < 0x580u; ui++) {
            uint32_t ua = 0x013f8b30u + ui * 0x50u;
            if (cp_read(&c, ua, urec, 0x50u) != 0) break;
            uint64_t up = rd64(urec + 0x20);
            uint32_t uk = rd32(urec + 0x08);
            uint32_t us = rd32(urec + 0x28);
            if ((up >= 0x500000000ULL && up < 0x600000000ULL) || uk == 0x43eu) {
                if (found5 < 20u) {
                    out_s("  u["); out_dec(ui); out_s("] key="); out_hex(uk);
                    out_s(" phys="); out_hex(up); out_s(" sz="); out_hex(us);
                    out_s(" ("); out_dec((int64_t)(us / 1024u)); out_s("KB)\n");
                }
                found5++;
            }
        }
        out_s("  total bank5/0x43e units="); out_dec(found5); out_s("\n");
    }

    /* Stage 5: Quick storage + memory check for Step 1B full-frame dump planning */
    dump_file("proc_mounts", "/proc/mounts", 1024u);
    dump_file("proc_meminfo", "/proc/meminfo", 512u);
    out_s("--- block_devs ---\n");
    static const char *const devs[] = {
        "/dev/mmca", "/dev/mmcb", "/dev/sxs_blk0", "/dev/sxs_blk1", "/dev/sda", "/dev/sda1"
    };
    for (int i = 0; i < 6; i++) {
        int bfd = open(devs[i], O_RDONLY);
        if (bfd >= 0) {
            uint64_t bsz = 0;
            int64_t irc = sc6(29, bfd, 0x80081272LL, (int64_t)&bsz, 0, 0, 0); /* BLKGETSIZE64 */
            close(bfd);
            out_s("  "); out_s(devs[i]); out_s(" rc="); out_dec(irc);
            out_s(" GB="); out_dec((int64_t)(bsz / 1000000000ULL)); out_s("\n");
        }
    }

    if (c.dmm_map_base) munmap(c.dmm_map_base, c.dmm_map_len);
    if (c.fd_mem_sync >= 0) close(c.fd_mem_sync);
    if (c.dmm_id && c.dmm_free) c.dmm_free(c.dmm_id);

    out_s("OUTCOME: RAW_STEP1_DONE\n");
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd);
    g_fd = -1;
}

__attribute__((constructor))
static void raw_step1_ctor(void) { run_step1(); }
