/* FX3 7.02 Internal RAW — Step 3A Prep: 100% Read-Only CFexpress Type A + Filesystems Probe
 * Zero writes to flash or any card!
 * Discovers:
 *   1. Exact /sys/block entry + /dev node for CFexpress Type A (nvme0n1, mmca, mmcb, sxs_blk0, etc.)
 *   2. Real read-only O_DIRECT speed (32 MB @ 2 MB chunks) on CFexpress Type A (expected ~600-800 MB/s!)
 *   3. Supported Linux kernel filesystems (/proc/filesystems -> vfat, exfat, ext4, etc.)
 *   4. First 512 bytes (MBR/GPT partition table type) of each card slot (100% read-only!).
 */
#include <stdint.h>
#include <stddef.h>

#define RESULT_PATH "/tmp_wbshd/readcheck_result.txt"
#define O_RDONLY    0
#define O_WRONLY    1
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_DIRECTORY 0x4000
#define O_DIRECT    0x10000
#define F_NEW       (O_WRONLY | O_CREAT | O_EXCL)
#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_PRIVATE 0x02
#define MAP_ANON    0x20
#define MAP_FAILED  ((void *)-1)

extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern int64_t pread(int fd, void *buf, uint64_t count, int64_t offset);
extern void   *mmap(void *addr, uint64_t length, int prot, int flags, int fd, int64_t offset);
extern int     munmap(void *addr, uint64_t length);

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
static void out_hex_bytes(const uint8_t *p, uint64_t n) {
    static const char H[] = "0123456789abcdef";
    char b[2];
    for (uint64_t i = 0; i < n; i++) { b[0]=H[p[i]>>4]; b[1]=H[p[i]&0xf]; out_raw(b, 2); }
}
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }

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

static void probe_dev(const char *dev, uint8_t *ram_buf) {
    int direct = 1;
    int fd = open(dev, O_RDONLY | O_DIRECT);
    if (fd < 0) { direct = 0; fd = open(dev, O_RDONLY); }
    if (fd < 0) return;
    uint64_t bsz = 0;
    (void)sc6(29, fd, 0x80081272LL, (int64_t)&bsz, 0, 0, 0);

    /* Read first 4KB (MBR/GPT partition info, read-only) */
    int64_t r0 = pread(fd, ram_buf, 4096u, 0);

    /* 32 MB read-only O_DIRECT speed test (16 x 2 MB chunks) */
    const uint32_t csz = 2u * 1024u * 1024u;
    const uint32_t iters = 16u;
    uint64_t t0 = mono_us();
    uint32_t ok_n = 0;
    for (uint32_t k = 0; k < iters; k++) {
        if (pread(fd, ram_buf, csz, (int64_t)((uint64_t)(k + 8u) * csz)) != (int64_t)csz) break;
        ok_n++;
    }
    uint64_t dt = mono_us() - t0;
    close(fd);

    uint64_t mb_x10 = (dt > 0 && ok_n > 0)
        ? (((uint64_t)ok_n * (uint64_t)csz * 10000000ULL) / (dt * 1048576ULL)) : 0ULL;
    out_s("  "); out_s(dev); out_s(direct ? " (O_DIRECT)" : " (cached)");
    out_s(" GB="); out_dec((int64_t)(bsz / 1000000000ULL));
    out_s(" ok="); out_dec(ok_n); out_s("/"); out_dec(iters);
    out_s(" dt="); out_dec((int64_t)dt); out_s("us rate=");
    out_dec((int64_t)(mb_x10 / 10ULL)); out_s("."); out_dec((int64_t)(mb_x10 % 10ULL));
    out_s(" MB/s\n");
    if (r0 >= 512) {
        /* Re-read sector 0 quickly if needed? Actually print sig bytes from a clean 4KB read */
        int fd2 = open(dev, O_RDONLY);
        if (fd2 >= 0) {
            uint8_t s0[512];
            if (pread(fd2, s0, 512u, 0) == 512) {
                out_s("    mbr_part0 (0x1be..0x1cd): "); out_hex_bytes(s0 + 0x1be, 16u);
                out_s(" sig="); out_hex_bytes(s0 + 0x1fe, 2u); out_s("\n");
            }
            close(fd2);
        }
    }
}

static void run_cfe_probe(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd; g_tot = 0;

    out_s("readcheck 1 level 95\neuid 0\n");
    out_s("== FX3 7.02 CFexpress Type A + Filesystems Read-Only Probe ==\n");

    dump_file("proc_filesystems", "/proc/filesystems", 1024u);
    dump_file("proc_partitions",  "/proc/partitions",  1024u);

    out_s("--- /sys/block (non-ram/loop/nflash) ---\n");
    int dfd = open("/sys/block", O_RDONLY | O_DIRECTORY);
    if (dfd >= 0) {
        uint8_t dbuf[2048];
        for (;;) {
            int64_t n = sc6(61, dfd, (int64_t)dbuf, sizeof(dbuf), 0, 0, 0);
            if (n <= 0) break;
            int64_t pos = 0;
            while (pos < n) {
                uint16_t reclen = rd16(dbuf + pos + 16);
                const char *nm = (const char *)(dbuf + pos + 19);
                if (nm[0] != '.' && !(nm[0]=='r'&&nm[1]=='a'&&nm[2]=='m') &&
                    !(nm[0]=='l'&&nm[1]=='o'&&nm[2]=='o') && !(nm[0]=='c'&&nm[1]=='n'&&nm[2]=='f')) {
                    out_s("  "); out_s(nm); out_s("\n");
                }
                if (reclen == 0) break;
                pos += reclen;
            }
        }
        close(dfd);
    }

    uint8_t *ram = (uint8_t *)mmap(NULL, 2u * 1024u * 1024u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (ram != MAP_FAILED) {
        out_s("--- Card Slot O_DIRECT Speed (32MB read-only) ---\n");
        static const char *const devs[] = {
            "/dev/nvme0n1", "/dev/nvme1n1", "/dev/mmca", "/dev/mmcb",
            "/dev/sxs_blk0", "/dev/sxs_blk1", "/dev/cfxa", "/dev/cfxb", "/dev/sda"
        };
        for (int i = 0; i < 9; i++) probe_dev(devs[i], ram);
        munmap(ram, 2u * 1024u * 1024u);
    }

    out_s("OUTCOME: CFE_PROBE_DONE\n");
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd); g_fd = -1;
}

__attribute__((constructor))
static void cfe_probe_ctor(void) { run_cfe_probe(); }
