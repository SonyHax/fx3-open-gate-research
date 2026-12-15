/* FX3 7.02 Internal RAW — Step 2: Real AArch64 CinemaDNG Encoder + Card Speed Benchmark
 *
 * 100% RAM-ONLY, ZERO FLASH WRITES, ZERO CARD WRITES.
 * Safe for dlopen() constructor: ZERO pthread_create (avoids glibc dl_load_lock!), uses only 4MB
 * anon RAM scratch, and uses raw Linux fork()/wait4() to time real 4-core parallel tile encoding!
 */
#include <stdint.h>
#include <stddef.h>
#include "lj92_dng.h"

#define RESULT_PATH "/tmp_wbshd/readcheck_result.txt"
#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_DIRECTORY 0x4000  /* AArch64 Linux O_DIRECTORY */
#define O_DIRECT    0x10000 /* AArch64 Linux O_DIRECT */
#define O_SYNC      0x101000
#define F_NEW       (O_WRONLY | O_CREAT | O_EXCL)
#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_SHARED  0x01
#define MAP_PRIVATE 0x02
#define MAP_ANON    0x20
#define MAP_FAILED  ((void *)-1)
#define RTLD_DEFAULT ((void *)0)
#define RTLD_LAZY    1

#define CP_SSRW_DESC 0x0117bdf8u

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

static void dump_short_file(const char *label, const char *path, uint32_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    char buf[256];
    uint32_t got = 0;
    out_s("  "); out_s(label); out_s(": ");
    while (got < cap) {
        uint32_t w = cap - got;
        if (w > sizeof(buf)) w = sizeof(buf);
        int64_t n = read(fd, buf, w);
        if (n <= 0) break;
        for (int64_t i = 0; i < n; i++) if (buf[i] == '\n') buf[i] = ' ';
        out_raw(buf, (uint64_t)n);
        got += (uint32_t)n;
    }
    close(fd);
    out_s("\n");
}

struct bctx {
    sen_dma_fn       sen_dma;
    dmm_free_fn      dmm_free;
    osal_valloc_fn   osal_valloc;
    osal_snd_msg_fn  osal_snd_msg;
    osal_rcv_tmo_fn  osal_rcv_tmo;
    osal_free_msg_fn osal_free_msg;
    osal_set_src_fn  osal_set_src;
    osal_dyn_id_fn   osal_dyn_id;
};

static uint64_t uipc_dmm_alloc(struct bctx *c, uint32_t tp, uint16_t req_sz,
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

static uint32_t encode_one_strip(int mode, const struct lj92_tables *tbl, const uint16_t *src,
                                 uint32_t stride_u16, uint32_t w, uint32_t h, uint8_t *out) {
    if (mode == 0) return lj92_encode_strip(tbl, src, stride_u16, w, h, out);
    if (mode == 1) return pack_12bit_log_strip(tbl, src, stride_u16, w, h, out);
    return pack_10bit_log_strip(tbl, src, stride_u16, w, h, out);
}

/* Safe single-threaded full-frame (4 x 602-row tiles reusing one 4MB scratch) + true 4-core fork() timing! */
static void run_enc_bench(const char *name, int mode, const struct lj92_tables *tbl,
                          const uint16_t *frame, uint32_t stride_u16, uint32_t w, uint32_t h,
                          uint8_t *strip_scratch) {
    uint32_t rps = h / 4u; /* 602 rows */
    uint64_t t0 = mono_us();
    uint32_t tot_b = 0;
    for (int s = 0; s < 4; s++) {
        tot_b += encode_one_strip(mode, tbl, frame + (size_t)((uint32_t)s * rps) * stride_u16,
                                  stride_u16, w, rps, strip_scratch);
    }
    uint64_t dt1 = mono_us() - t0;

    /* Real 4-core parallel timing via raw Linux clone(SIGCHLD=17) + wait4 (zero glibc pthread/dl_load_lock!) */
    uint64_t t4_0 = mono_us();
    int64_t pids[3] = { -1, -1, -1 };
    for (int s = 1; s < 4; s++) {
        int64_t pid = sc6(220, 17, 0, 0, 0, 0, 0); /* NR_clone(SIGCHLD) = fork */
        if (pid == 0) {
            (void)encode_one_strip(mode, tbl, frame + (size_t)((uint32_t)s * rps) * stride_u16,
                                   stride_u16, w, rps, strip_scratch);
            sc6(94, 0, 0, 0, 0, 0, 0); /* NR_exit_group(0) */
        }
        pids[s - 1] = pid;
    }
    (void)encode_one_strip(mode, tbl, frame, stride_u16, w, rps, strip_scratch);
    for (int s = 0; s < 3; s++) {
        if (pids[s] > 0) {
            int st = 0;
            sc6(260, pids[s], (int64_t)&st, 0, 0, 0, 0); /* NR_wait4 */
        }
    }
    uint64_t dt4 = mono_us() - t4_0;

    uint64_t mb_x100 = ((uint64_t)tot_b * 100ULL) / 1048576ULL;
    uint64_t mbs24_x10 = ((uint64_t)tot_b * 24ULL * 10ULL) / 1048576ULL;
    out_s("  "); out_s(name);
    out_s(": 1core="); out_dec((int64_t)(dt1 / 1000ULL)); out_s("."); out_dec((int64_t)((dt1 % 1000ULL) / 100ULL));
    out_s("ms  4core="); out_dec((int64_t)(dt4 / 1000ULL)); out_s("."); out_dec((int64_t)((dt4 % 1000ULL) / 100ULL));
    out_s("ms  size="); out_dec((int64_t)(mb_x100 / 100ULL)); out_s(".");
    if ((mb_x100 % 100ULL) < 10ULL) out_s("0");
    out_dec((int64_t)(mb_x100 % 100ULL)); out_s("MB  24p=");
    out_dec((int64_t)(mbs24_x10 / 10ULL)); out_s("."); out_dec((int64_t)(mbs24_x10 % 10ULL));
    out_s(" MB/s\n");
}

static void list_sys_block(void) {
    out_s("--- /sys/block ---\n");
    int dfd = open("/sys/block", O_RDONLY | O_DIRECTORY);
    if (dfd < 0) { out_s("  (open failed)\n"); return; }
    uint8_t dbuf[2048];
    for (;;) {
        int64_t n = sc6(61, dfd, (int64_t)dbuf, sizeof(dbuf), 0, 0, 0);
        if (n <= 0) break;
        int64_t pos = 0;
        while (pos < n) {
            uint16_t reclen = rd16(dbuf + pos + 16);
            const char *nm = (const char *)(dbuf + pos + 19);
            if (nm[0] != '.') { out_s("  "); out_s(nm); out_s("\n"); }
            if (reclen == 0) break;
            pos += reclen;
        }
    }
    close(dfd);
}

static void bench_blk_ro(const char *dev, uint8_t *ram_buf) {
    int direct = 1;
    int fd = open(dev, O_RDONLY | O_DIRECT);
    if (fd < 0) { direct = 0; fd = open(dev, O_RDONLY); }
    if (fd < 0) return;
    uint64_t bsz = 0;
    (void)sc6(29, fd, 0x80081272LL, (int64_t)&bsz, 0, 0, 0);
    const uint32_t csz = 512u * 1024u;
    const uint32_t iters = 16u; /* 8 MB read-only */
    uint64_t t0 = mono_us();
    uint32_t ok_n = 0;
    int64_t last_rd = 0;
    for (uint32_t k = 0; k < iters; k++) {
        last_rd = pread(fd, ram_buf, csz, (int64_t)((uint64_t)(k + 16u) * csz));
        if (last_rd != (int64_t)csz) break;
        ok_n++;
    }
    uint64_t dt = mono_us() - t0;
    close(fd);
    uint64_t mb_x10 = (dt > 0 && ok_n > 0)
        ? (((uint64_t)ok_n * (uint64_t)csz * 10000000ULL) / (dt * 1048576ULL)) : 0ULL;
    out_s("  "); out_s(dev); out_s(direct ? " (O_DIRECT)" : " (cached)");
    out_s(" GB="); out_dec((int64_t)(bsz / 1000000000ULL));
    out_s(" ok="); out_dec(ok_n); out_s("/"); out_dec(iters);
    out_s(" rd="); out_dec(last_rd);
    out_s(" dt="); out_dec((int64_t)dt); out_s("us rate=");
    out_dec((int64_t)(mb_x10 / 10ULL)); out_s("."); out_dec((int64_t)(mb_x10 % 10ULL));
    out_s(" MB/s\n");
}

static void run_step2(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd; g_tot = 0;

    out_s("readcheck 1 level 95\neuid 0\n");
    out_s("== FX3 7.02 Internal RAW Step 2: 4-Core CinemaDNG + Card Speed Benchmark ==\n");

    out_s("--- CPU Topology ---\n");
    int cfd = open("/proc/cpuinfo", O_RDONLY);
    if (cfd >= 0) {
        char buf[1024]; int ncores = 0; int64_t n;
        while ((n = read(cfd, buf, sizeof(buf))) > 0) {
            for (int64_t i = 0; i + 9 < n; i++) {
                if (buf[i]=='p'&&buf[i+1]=='r'&&buf[i+2]=='o'&&buf[i+3]=='c'&&
                    buf[i+4]=='e'&&buf[i+5]=='s'&&buf[i+6]=='s'&&buf[i+7]=='o'&&buf[i+8]=='r') ncores++;
            }
        }
        close(cfd);
        out_s("  online_cores="); out_dec(ncores); out_s("\n");
    }
    dump_short_file("cpu0_cur_khz", "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", 32);
    dump_short_file("cpu0_max_khz", "/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq", 32);
    dump_short_file("cpu_online",   "/sys/devices/system/cpu/online", 32);

    list_sys_block();
    uint8_t *blk_buf = (uint8_t *)mmap(NULL, 512u * 1024u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (blk_buf != MAP_FAILED) {
        out_s("--- Read-Only Storage Speed (8MB O_DIRECT, anon RAM buf) ---\n");
        static const char *const devs[] = {
            "/dev/mmca", "/dev/mmcb", "/dev/nvme0n1", "/dev/nvme1n1",
            "/dev/sxs_blk0", "/dev/sxs_blk1", "/dev/sda"
        };
        for (int i = 0; i < 7; i++) bench_blk_ro(devs[i], blk_buf);
        munmap(blk_buf, 512u * 1024u);
    }

    struct bctx c;
    for (uint64_t i = 0; i < sizeof(c); i++) ((uint8_t *)&c)[i] = 0;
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

    uint32_t dmm_id = 0, dmm_gsz = 0;
    uint64_t dmm_phys = uipc_dmm_alloc(&c, 0x192u, 0x1000u, &dmm_id, &dmm_gsz);
    if (dmm_phys && dmm_gsz >= 0x13b1800u && c.sen_dma) {
        int fd_sync = open("/dev/mem", O_RDWR | O_SYNC);
        uint64_t page = dmm_phys & ~0xfffULL, off = dmm_phys - page;
        uint32_t mlen = (uint32_t)((off + dmm_gsz + 0xfffULL) & ~0xfffULL);
        void *msync = (fd_sync >= 0) ? mmap(NULL, mlen, PROT_READ | PROT_WRITE, MAP_SHARED, fd_sync, (int64_t)page) : MAP_FAILED;

        if (msync != MAP_FAILED) {
            uint8_t *p_sync = (uint8_t *)msync + off;
            uint8_t b64[64];
            uint32_t line = CP_SSRW_DESC & ~63u, loff = CP_SSRW_DESC - line;
            uint64_t raw_phys = 0;
            uint16_t sw = 0, sh = 0, vw = 0, vh = 0;
            if (c.sen_dma(0u, (uint64_t)line, dmm_phys, 64u) == 0u) {
                __asm__ volatile("dsb sy" ::: "memory");
                for (uint32_t i = 0; i < 64u - loff; i++) b64[i] = p_sync[loff + i];
                if (c.sen_dma(0u, (uint64_t)(line + 64u), dmm_phys, 64u) == 0u) {
                    __asm__ volatile("dsb sy" ::: "memory");
                    for (uint32_t i = 0; i < loff; i++) b64[(64u - loff) + i] = p_sync[i];
                }
                raw_phys = rd64(b64 + 0x08);
                sw = rd16(b64 + 0x20); sh = rd16(b64 + 0x22);
                vw = rd16(b64 + 0x28); vh = rd16(b64 + 0x2a);
            }
            out_s("ssrw: phys="); out_hex(raw_phys);
            out_s(" stride="); out_dec(sw); out_s("x"); out_dec(sh);
            out_s(" valid="); out_dec(vw); out_s("x"); out_dec(vh); out_s("\n");

            /* If SSRW was cleared by cold reboot, still benchmark on synthetic realistic noise in dmm_buf! */
            int have_real = (raw_phys >= 0x500000000ULL && sw == 4288u && sh == 2408u);
            if (have_real) {
                int fd_dma = open("/dev/pcidma", O_RDWR);
                uint32_t fbytes = 4288u * 2408u * 2u;
                uint32_t done = 0;
                uint64_t t0 = mono_us();
                uint64_t dma_base = (raw_phys >= 0x800000000ULL) ? (raw_phys - 0x800000000ULL) : raw_phys;
                while (fd_dma >= 0 && done < fbytes) {
                    uint32_t take = 4u * 1024u * 1024u;
                    if (take > fbytes - done) take = (fbytes - done + 63u) & ~63u;
                    if (done + take > dmm_gsz) take = dmm_gsz - done;
                    struct { uint8_t b0, b1, dir, b3; uint32_t size; uint64_t src, dst; } req;
                    req.b0 = 0; req.b1 = 5; req.dir = 0; req.b3 = 0;
                    req.size = take; req.src = dma_base + done; req.dst = dmm_phys + done;
                    if (sc6(29, fd_dma, 0x40185001LL, (int64_t)&req, 0, 0, 0) != 0) break;
                    done += take;
                }
                uint64_t dt_dma = mono_us() - t0;
                if (fd_dma >= 0) close(fd_dma);
                __asm__ volatile("dsb sy" ::: "memory");
                out_s("dma_20.6MB: dt="); out_dec((int64_t)(dt_dma / 1000ULL)); out_s(".");
                out_dec((int64_t)((dt_dma % 1000ULL) / 100ULL)); out_s(" ms\n");
            } else {
                out_s("note: SSRW inactive after reboot — benchmarking encoder on realistic synthetic 4288x2408 Bayer frame\n");
                uint16_t *wpx = (uint16_t *)p_sync;
                uint32_t seed = 0x12345678u;
                for (uint32_t y = 0; y < 2408u; y++) {
                    uint16_t base = (uint16_t)(1024u + (y * 20u));
                    for (uint32_t x = 0; x < 4288u; x++) {
                        seed = seed * 1664525u + 1013904223u;
                        wpx[(size_t)y * 4288u + x] = (uint16_t)(base + (x * 4u) + ((seed >> 24) & 0x7fu));
                    }
                }
            }

            /* Try cached /dev/mem mmap (opened AFTER DMA!) to compare cached vs O_SYNC encoder speed! */
            int fd_cach = open("/dev/mem", O_RDONLY);
            void *mcach = (fd_cach >= 0) ? mmap(NULL, mlen, PROT_READ, MAP_SHARED, fd_cach, (int64_t)page) : MAP_FAILED;
            const uint16_t *src_px = (const uint16_t *)p_sync;
            if (mcach != MAP_FAILED) {
                const uint16_t *pc = (const uint16_t *)((uint8_t *)mcach + off);
                int match = (pc[0] == ((const uint16_t *)p_sync)[0] && pc[1000000] == ((const uint16_t *)p_sync)[1000000]);
                out_s("cached_devmem_match="); out_dec(match); out_s("\n");
                if (match) src_px = pc;
            }

            /* Only 5MB scratch (single strip max size, COW-isolated per fork child!) */
            uint8_t *strip_buf = (uint8_t *)mmap(NULL, 5u * 1024u * 1024u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
            static struct lj92_tables t12, t10;
            lj92_build_log_tables(&t12, 12u);
            lj92_build_log_tables(&t10, 10u);

            if (strip_buf != MAP_FAILED) {
                out_s("--- Real 4264x2408 FX3 CinemaDNG Encoder Benchmark (1-core vs 4-core fork) ---\n");
                run_enc_bench("LJ92_12bitLog", 0, &t12, src_px, 4288u, 4264u, 2408u, strip_buf);
                run_enc_bench("LJ92_10bitLog", 0, &t10, src_px, 4288u, 4264u, 2408u, strip_buf);
                run_enc_bench("Pack_12bitLog", 1, &t12, src_px, 4288u, 4264u, 2408u, strip_buf);
                run_enc_bench("Pack_10bitLog", 2, &t10, src_px, 4288u, 4264u, 2408u, strip_buf);
                munmap(strip_buf, 5u * 1024u * 1024u);
            }
            if (mcach != MAP_FAILED) munmap(mcach, mlen);
            if (fd_cach >= 0) close(fd_cach);
            munmap(msync, mlen);
        }
        if (fd_sync >= 0) close(fd_sync);
    }
    if (dmm_id && c.dmm_free) c.dmm_free(dmm_id);

    out_s("OUTCOME: RAW_STEP2_DONE\n");
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd); g_fd = -1;
}

__attribute__((constructor))
static void raw_step2_ctor(void) { run_step2(); }
