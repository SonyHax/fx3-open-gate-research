/* FX3 7.02 Internal RAW — RAM-Only Launcher (libJit_fx3_raw_launch.so <= 65,520 B)
 * Zero flash writes! Decompresses embedded fx3_raw_recd to /tmp_wbshd/fx3_raw_recd,
 * double-forks it into the background, waits 250ms, and prints its PID + live log.
 */
#include <stdint.h>
#include <stddef.h>
#include "raw_recd_payload.h"

#define RESULT_PATH "/tmp_wbshd/readcheck_result.txt"
#define DAEMON_PATH "/tmp_wbshd/fx3_raw_recd"
#define LOG_PATH    "/tmp_wbshd/fx3_raw_rec.log"
#define PID_PATH    "/tmp_wbshd/fx3_raw_recd.pid"

#define O_RDONLY 0
#define O_WRONLY 1
#define O_RDWR   2
#define O_CREAT  0x40
#define O_EXCL   0x80
#define O_TRUNC  0x200
#define F_NEW    (O_WRONLY | O_CREAT | O_EXCL)
#define F_OVER   (O_WRONLY | O_CREAT | O_TRUNC)
#define PROT_READ  1
#define PROT_WRITE 2
#define O_SYNC   0x101000
#define MAP_SHARED  0x01
#define MAP_PRIVATE 0x02
#define MAP_ANON    0x20
#define MAP_FAILED  ((void *)-1)
#define RTLD_DEFAULT ((void *)0)

extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern void   *mmap(void *addr, uint64_t length, int prot, int flags, int fd, int64_t offset);
extern int     munmap(void *addr, uint64_t length);
extern int     usleep(uint32_t usec);
extern void   *dlsym(void *handle, const char *symbol);

typedef uint64_t (*dmm_alloc_fn)(uint32_t size, uint32_t *out_id);
typedef void     (*dmm_free_fn)(uint32_t id);
typedef uint32_t (*sen_dma_fn)(uint32_t dir, uint64_t src, uint64_t dst, uint32_t size);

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

/* Exact LZSS decompressor matching build_raw_rec.py */
static uint32_t lzss_decompress(const uint8_t *src, uint32_t slen, uint8_t *dst, uint32_t dcap) {
    uint32_t si = 0, di = 0;
    while (si < slen && di < dcap) {
        uint8_t flags = src[si++];
        for (int bit = 0; bit < 8 && si < slen && di < dcap; bit++) {
            if (flags & (1u << bit)) {
                if (si + 1u >= slen) return di;
                uint16_t tok = (uint16_t)src[si] | ((uint16_t)src[si + 1u] << 8);
                si += 2u;
                uint32_t dist = ((uint32_t)tok >> 4) + 1u;
                uint32_t len  = ((uint32_t)tok & 0xfu) + 3u;
                if (dist > di) return 0;
                for (uint32_t k = 0; k < len && di < dcap; k++) dst[di] = dst[di - dist], di++;
            } else {
                dst[di++] = src[si++];
            }
        }
    }
    return di;
}

static void dump_file(const char *label, const char *path, uint32_t cap) {
    out_s("--- "); out_s(label); out_s(" ---\n");
    int fd = open(path, O_RDONLY);
    if (fd < 0) { out_s("(not found)\n"); return; }
    char buf[512]; uint32_t got = 0;
    while (got < cap) {
        uint32_t w = cap - got; if (w > sizeof(buf)) w = sizeof(buf);
        int64_t n = read(fd, buf, w);
        if (n <= 0) break;
        out_raw(buf, (uint64_t)n);
        got += (uint32_t)n;
    }
    close(fd);
    out_s("\n");
}

static void run_launch(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd; g_tot = 0;

    out_s("readcheck 1 level 95\neuid 0\n");
    out_s("== FX3 7.02 Internal RAW Step 3: RAM-Only 4.2K 24p CinemaDNG Recorder Launcher ==\n");
    dump_file("prev_fx3_raw_rec.log", LOG_PATH, 2048u);

    /* Arm Sony headless HDMI RAW flags immediately using proven senser sen_dma_transfer! */
    dmm_alloc_fn da = (dmm_alloc_fn)dlsym(RTLD_DEFAULT, "_Z9dmm_allocjPj");
    dmm_free_fn  df = (dmm_free_fn)dlsym(RTLD_DEFAULT, "_Z8dmm_freej");
    sen_dma_fn   sd = (sen_dma_fn)dlsym(RTLD_DEFAULT, "sen_dma_transfer");
    if (da && df && sd) {
        uint32_t did = 0;
        uint64_t dph = da(0x1000u, &did);
        int mfd = open("/dev/mem", O_RDWR | O_SYNC);
        if (dph && mfd >= 0) {
            uint64_t pg = dph & ~0xfffULL, po = dph - pg;
            void *mm = mmap(NULL, 8192u, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, (int64_t)pg);
            if (mm != MAP_FAILED) {
                uint8_t *p = (uint8_t *)mm + po;
                uint32_t line = 0x0147e780u, loff = 0x0147e7a8u - line;
                if (sd(0u, (uint64_t)line, dph, 64u) == 0u) {
                    __asm__ volatile("dsb sy" ::: "memory");
                    uint8_t *d = p + loff;
                    d[3]=1; d[5]=1; d[6]=1; d[7]=1; d[8]=1; d[9]=1; d[10]=1; d[11]=0; d[12]=1; d[13]=1; d[14]=1;
                    __asm__ volatile("dsb sy" ::: "memory");
                    uint32_t wrc = sd(1u, dph, (uint64_t)line, 64u);
                    out_s("pre_arm_headless_raw rc="); out_dec(wrc); out_s("\n");
                }
                munmap(mm, 8192u);
            }
        }
        if (mfd >= 0) close(mfd);
        if (did) df(did);
    }

    uint8_t *raw = (uint8_t *)mmap(NULL, (RAW_RECD_LEN + 4095u) & ~4095u,
                                   PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) {
        out_s("!! mmap failed\nOUTCOME: RAW_LAUNCH_DONE\n");
        close(g_fd); g_fd = -1; return;
    }
    uint32_t got = lzss_decompress(RAW_RECD_LZSS, RAW_RECD_LZSS_LEN, raw, RAW_RECD_LEN);
    out_s("decompressed: "); out_dec(got); out_s(" / "); out_dec(RAW_RECD_LEN); out_s(" B\n");

    if (got == RAW_RECD_LEN) {
        (void)sc6(35, -100, (int64_t)DAEMON_PATH, 0, 0, 0, 0); /* unlinkat */
        int dfd = open(DAEMON_PATH, F_OVER, 0755);
        if (dfd >= 0) {
            uint32_t wr_tot = 0;
            while (wr_tot < got) {
                int64_t w = write(dfd, raw + wr_tot, got - wr_tot);
                if (w <= 0) break;
                wr_tot += (uint32_t)w;
            }
            close(dfd);
            (void)sc6(53, -100, (int64_t)DAEMON_PATH, 0755, 0, 0, 0); /* fchmodat */
            out_s("wrote "); out_s(DAEMON_PATH); out_s(": "); out_dec(wr_tot); out_s(" B\n");

            if (wr_tot == got) {
                /* Double-fork clean daemon launch (zero zombie, detached from senser!) */
                int64_t p1 = sc6(220, 17, 0, 0, 0, 0, 0); /* clone(SIGCHLD) */
                if (p1 == 0) {
                    (void)sc6(157, 0, 0, 0, 0, 0, 0); /* setsid */
                    int64_t p2 = sc6(220, 17, 0, 0, 0, 0, 0);
                    if (p2 == 0) {
                        int nfd = open("/dev/null", O_RDWR);
                        if (nfd >= 0) {
                            sc6(24, nfd, 0, 0, 0, 0, 0); /* dup3 stdin */
                            sc6(24, nfd, 1, 0, 0, 0, 0); /* dup3 stdout */
                            sc6(24, nfd, 2, 0, 0, 0, 0); /* dup3 stderr */
                            if (nfd > 2) close(nfd);
                        }
                        const char *argv[2] = { DAEMON_PATH, NULL };
                        const char *envp[2] = { "LD_LIBRARY_PATH=/usr/lib:/lib", NULL };
                        sc6(221, (int64_t)DAEMON_PATH, (int64_t)argv, (int64_t)envp, 0, 0, 0); /* execve */
                        sc6(94, 127, 0, 0, 0, 0, 0); /* exit_group */
                    }
                    sc6(94, 0, 0, 0, 0, 0, 0);
                } else if (p1 > 0) {
                    int st = 0;
                    sc6(260, p1, (int64_t)&st, 0, 0, 0, 0); /* wait4 p1 */
                    out_s("launched double-fork ok\n");
                }
            }
        } else {
            out_s("!! open DAEMON_PATH failed\n");
        }
    }
    munmap(raw, (RAW_RECD_LEN + 4095u) & ~4095u);

    usleep(350000u); /* Give fx3_raw_recd 350ms to arm headless HDMI RAW & write log */
    dump_file("fx3_raw_recd.pid", PID_PATH, 64u);
    dump_file("fx3_raw_rec.log",  LOG_PATH, 2048u);

    out_s("OUTCOME: RAW_LAUNCH_DONE\n");
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd); g_fd = -1;
}

__attribute__((constructor))
static void raw_launch_ctor(void) { run_launch(); }
