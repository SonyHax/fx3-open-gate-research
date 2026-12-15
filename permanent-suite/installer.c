/* Guarded FX3 7.02 Permanent Open-Gate Installer & Uninstaller (-DMODE_UNINSTALL=0 or 1).
 *
 * HIBERNATION-SAFE ARCHITECTURE (zero Sony ELF binaries modified, zero new files on /usr!):
 *   - Installs standalone daemon to /setting/opengated (/dev/nflasha2 vfat RW, outside /usr ext2).
 *   - Modifies ONLY /usr/bin/startBTCore.sh (503 bytes) **IN-PLACE** (O_WRONLY, NO O_TRUNC, NO rename,
 *     EXACT same 503-byte length, EXACT same ext2 inode & data block!) so Sony's nflasha5 hibernation
 *     snapshot's cached dentry+inode ALWAYS reads our exact 503-byte script fresh from disk at 430ms
 *     on EVERY power-switch wake and EVERY battery pull!
 *   - Cleans up any earlier /usr/bin/fserr.sh, /usr/bin/get_finger_print.sh, /usr/bin/opengated,
 *     and /usr/lib/libIMDB.so edits back to 100% factory stock.
 *
 * LIVE PRE-FLIGHT GATE (BEFORE touching /usr):
 *   Writes /setting/opengated and executes `/setting/opengated --self-check` live on the FX3,
 *   proving /setting executes ELF binaries cleanly AND all 7 hardware subsystems pass (38/38 guards,
 *   live C1 key 0x66, direct UIPC Tally LED). Aborts with 0 writes to /usr if anything fails.
 */
#include <stdint.h>
#include <stddef.h>

#if !MODE_UNINSTALL
#include "og_payload.h"
#endif

#define RESULT_PATH       "/tmp_wbshd/readcheck_result.txt"
#define DAEMON_PATH       "/setting/opengated"
#define DAEMON_TMP        "/setting/opengated.tmp"
#define DAEMON_SELFCHECK  "/tmp_wbshd/opengated_selfcheck.txt"

#define BT_PATH           "/usr/bin/startBTCore.sh"
#define BT_BAK_SET        "/setting/startBTCore.sh.stock"
#define BT_STOCK_SIZE     503u

#define FSERR_PATH        "/usr/bin/fserr.sh"
#define FSERR_TMP         "/usr/bin/fserr.sh.ogtmp"
#define FSERR_BAK_USR     "/usr/bin/fserr.sh.stock"
#define FSERR_BAK_SET     "/setting/fserr.sh.stock"
#define FSERR_STOCK_SIZE  707u

#define GFP_PATH          "/usr/bin/get_finger_print.sh"
#define GFP_TMP           "/usr/bin/get_finger_print.sh.ogtmp"
#define GFP_BAK_USR       "/usr/bin/get_finger_print.sh.stock"
#define GFP_BAK_SET       "/setting/get_finger_print.sh.stock"
#define GFP_STOCK_SIZE    168u

#define IMDB_PATH         "/usr/lib/libIMDB.so"
#define IMDB_TMP          "/usr/lib/libIMDB.so.ogtmp"
#define IMDB_BAK_USR      "/usr/lib/libIMDB.so.stock"
#define IMDB_BAK_SET      "/setting/libIMDB.so.stock"
#define IMDB_SIZE         71536u

#define OLD_OG_SO         "/usr/lib/libopengate.so"
#define OLD_OG_DAEMON     "/usr/bin/opengated"
#define OG_PERSIST_PATH   "/setting/open_gate.dat"

#define O_RDONLY          0
#define O_WRONLY          1
#define O_CREAT           0x40
#define O_EXCL            0x80
#define O_TRUNC           0x200
#define F_NEW             (O_WRONLY | O_CREAT | O_EXCL)

#define MS_RDONLY         1UL
#define MS_REMOUNT        32UL

#define NR_mount          40
#define NR_fchmodat       53
#define NR_unlinkat       35
#define NR_sync           81
#define NR_geteuid        175
#define AT_FDCWD          (-100)

extern void   *dlsym(void *handle, const char *symbol);
extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern int64_t pwrite(int fd, const void *buf, uint64_t count, int64_t offset);
extern int     fsync(int fd);
extern int     rename(const char *oldpath, const char *newpath);
extern int     usleep(uint32_t usec);
extern int     system(const char *cmd);

static inline int64_t sc6(int64_t nr, int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t a4, int64_t a5) {
    register int64_t x8 __asm__("x8") = nr;
    register int64_t x0 __asm__("x0") = a0;
    register int64_t x1 __asm__("x1") = a1;
    register int64_t x2 __asm__("x2") = a2;
    register int64_t x3 __asm__("x3") = a3;
    register int64_t x4 __asm__("x4") = a4;
    register int64_t x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
    return x0;
}

static int64_t sys_remount(const char *target, unsigned long flags) {
    return sc6(NR_mount, 0, (int64_t)target, 0, (int64_t)flags, 0, 0);
}
static int64_t sys_chmod(const char *path, uint32_t mode) {
    return sc6(NR_fchmodat, AT_FDCWD, (int64_t)path, (int64_t)mode, 0, 0, 0);
}
static int64_t sys_unlink(const char *path) {
    return sc6(NR_unlinkat, AT_FDCWD, (int64_t)path, 0, 0, 0, 0);
}
static void sys_sync(void) {
    sc6(NR_sync, 0, 0, 0, 0, 0, 0);
}
static void drop_caches(void) {
    int fd = open("/proc/sys/vm/drop_caches", O_WRONLY);
    if (fd >= 0) { (void)write(fd, "3\n", 2); close(fd); }
}

/* Exact FX3 7.02 factory SHA-256 digests */
static const uint8_t SHA_IMDB_STOCK[32] = {
    0x6c,0xea,0xea,0x43,0x2b,0xc7,0xc4,0x64,0x58,0x97,0xc2,0xf1,0x27,0x29,0x41,0xb3,
    0x3b,0x0c,0x04,0x11,0x5e,0xc6,0x2f,0xfa,0x00,0x0b,0x37,0xfa,0xf3,0xd8,0x51,0x7d
};
static const uint8_t SHA_FSERR_STOCK[32] = {
    0xf3,0x4e,0xab,0xc4,0x1d,0x26,0x03,0xf8,0xe5,0x7e,0x19,0x27,0xcf,0x79,0xfb,0x92,
    0x7d,0x4f,0x17,0x00,0xdd,0xfb,0xd2,0xaa,0x62,0x2e,0x08,0x7e,0x4c,0xa6,0x2c,0x13
};
static const uint8_t SHA_GFP_STOCK[32] = {
    0x84,0x5f,0x5d,0x3c,0x5d,0x68,0x27,0xe9,0x71,0x93,0x21,0xd0,0x89,0x8e,0x81,0x99,
    0xae,0xae,0x4f,0x69,0x79,0x92,0x2f,0x1d,0xa8,0xb4,0x5d,0x0b,0x8c,0x1e,0x0f,0xf8
};
static const uint8_t SHA_BT_STOCK[32] = {
    0xe3,0xfa,0xbc,0x3c,0x31,0xba,0xfb,0x47,0x2b,0x5f,0x3e,0x83,0xd3,0x6c,0x2e,0x0c,
    0x0f,0xa5,0xd1,0xc7,0x17,0xe7,0xde,0x64,0xca,0x75,0xb9,0xab,0x0f,0x91,0x17,0xb1
};

/* Minimal freestanding SHA-256 */
static const uint32_t K256[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static inline uint32_t ror32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void sha256_block(uint32_t h[8], const uint8_t b[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)b[i*4] << 24) | ((uint32_t)b[i*4+1] << 16) | ((uint32_t)b[i*4+2] << 8) | (uint32_t)b[i*4+3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i-15], 7) ^ ror32(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = ror32(w[i-2], 17) ^ ror32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=h[0],bb=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        uint32_t maj = (a & bb) ^ (a & c) ^ (bb & c);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = c; c = bb; bb = a; a = t1 + t2;
    }
    h[0]+=a; h[1]+=bb; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
}

static void sha256_compute(const uint8_t *data, uint64_t len, uint8_t out[32]) {
    uint32_t h[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    uint64_t off = 0;
    while (off + 64ULL <= len) { sha256_block(h, data + off); off += 64ULL; }
    uint8_t tail[128];
    for (int i = 0; i < 128; i++) tail[i] = 0;
    uint64_t rem = len - off;
    for (uint64_t i = 0; i < rem; i++) tail[i] = data[off + i];
    tail[rem] = 0x80u;
    uint64_t pad_len = (rem < 56ULL) ? 64ULL : 128ULL;
    uint64_t bits = len * 8ULL;
    for (int i = 0; i < 8; i++) tail[pad_len - 1u - (uint64_t)i] = (uint8_t)(bits >> (i * 8));
    sha256_block(h, tail);
    if (pad_len == 128ULL) sha256_block(h, tail + 64);
    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)(h[i] >> 24);
        out[i*4+1] = (uint8_t)(h[i] >> 16);
        out[i*4+2] = (uint8_t)(h[i] >> 8);
        out[i*4+3] = (uint8_t)(h[i]);
    }
}

static int eq_bytes(const uint8_t *a, const uint8_t *b, uint64_t n) {
    for (uint64_t i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}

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
static void out_sha(const uint8_t d[32]) {
    static const char hx[] = "0123456789abcdef";
    char b[64];
    for (int i = 0; i < 32; i++) { b[i*2] = hx[d[i] >> 4]; b[i*2+1] = hx[d[i] & 0xf]; }
    out_raw(b, 64);
}

static int64_t read_all(const char *path, uint8_t *buf, uint64_t max_len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint64_t got = 0;
    while (got < max_len) {
        int64_t n = read(fd, buf + got, max_len - got);
        if (n < 0) { close(fd); return -2; }
        if (n == 0) break;
        got += (uint64_t)n;
    }
    uint8_t extra;
    int64_t more = read(fd, &extra, 1);
    close(fd);
    if (more > 0) return -3;
    return (int64_t)got;
}

static int write_all_sync(const char *path, const uint8_t *buf, uint64_t len, uint32_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, (int)mode);
    if (fd < 0) return -1;
    uint64_t pos = 0;
    while (pos < len) {
        int64_t w = write(fd, buf + pos, len - pos);
        if (w <= 0) { close(fd); return -2; }
        pos += (uint64_t)w;
    }
    int f = fsync(fd);
    close(fd);
    if (f != 0) return -3;
    sys_chmod(path, mode);
    return 0;
}

/* Overwrite existing file STRICTLY IN-PLACE (O_WRONLY, NO O_CREAT, NO O_TRUNC, NO rename!)
 * Preserves exact ext2 inode number, file size, and data block pointer for nflasha5 hibernation!
 */
static int write_inplace_sync(const char *path, const uint8_t *buf, uint64_t len) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    uint64_t pos = 0;
    while (pos < len) {
        int64_t w = pwrite(fd, buf + pos, len - pos, (int64_t)pos);
        if (w <= 0) { close(fd); return -2; }
        pos += (uint64_t)w;
    }
    int f = fsync(fd);
    close(fd);
    return (f == 0) ? 0 : -3;
}

struct indctr_state { int32_t on; int32_t ptn; int32_t kind; char str[8]; };
typedef void *(*get_inst_fn)(void);
typedef void  (*rel_inst_fn)(void);
typedef int   (*indctr_set_fn)(void *inst, int led_id, struct indctr_state *st);

static void blink_tally(int count) {
    get_inst_fn   gi = (get_inst_fn)dlsym(NULL, "_ZN14CIFInfraIndctr11GetInstanceEv");
    rel_inst_fn   ri = (rel_inst_fn)dlsym(NULL, "_ZN14CIFInfraIndctr15ReleaseInstanceEv");
    indctr_set_fn ss = (indctr_set_fn)dlsym(NULL, "_ZN14CIFInfraIndctr8SetStateEiRN11InfraIndctr6TStateE");
    if (!gi || !ss) return;
    void *inst = gi();
    if (!inst) return;
    static const int leds[4] = { 0x6a, 0x83, 0x67, 0xd2 };
    struct indctr_state on_s = { 1, -1, -1, {0} };
    struct indctr_state off_s = { 0, -1, -1, {0} };
    for (int b = 0; b < count; b++) {
        for (int i = 0; i < 4; i++) ss(inst, leds[i], &on_s);
        usleep(120000u);
        for (int i = 0; i < 4; i++) ss(inst, leds[i], &off_s);
        usleep(120000u);
    }
    if (ri) ri();
}

static uint8_t g_buf[96000];
static uint8_t g_verify[96000];
#if !MODE_UNINSTALL
static uint8_t g_bt_buf[2048];

/* Freestanding byte-aligned LZSS decompressor (4096B window, match 3..18B) */
static int64_t lzss_decompress(const uint8_t *src, uint32_t src_len, uint8_t *dst, uint32_t dst_cap) {
    uint32_t si = 0, di = 0;
    while (si < src_len && di < dst_cap) {
        uint8_t flags = src[si++];
        for (int bit = 0; bit < 8 && si < src_len && di < dst_cap; bit++) {
            if (flags & (1u << bit)) {
                if (si + 1u >= src_len) return -1;
                uint16_t tok = (uint16_t)src[si] | ((uint16_t)src[si + 1u] << 8);
                si += 2u;
                uint32_t dist = (uint32_t)(tok >> 4) + 1u;
                uint32_t ln   = (uint32_t)(tok & 0xFu) + 3u;
                if (dist > di || di + ln > dst_cap) return -2;
                for (uint32_t k = 0; k < ln; k++) {
                    dst[di] = dst[di - dist];
                    di++;
                }
            } else {
                dst[di++] = src[si++];
            }
        }
    }
    return (int64_t)di;
}
#endif

static int restore_stock_file(const char *dst, const char *tmp, const char *bak1, const char *bak2,
                              uint32_t exp_len, const uint8_t exp_sha[32], const char *label) {
    int64_t n = read_all(dst, g_buf, sizeof(g_buf));
    uint8_t sha[32];
    if (n == (int64_t)exp_len && (sha256_compute(g_buf, exp_len, sha), eq_bytes(sha, exp_sha, 32))) {
        out_s(label); out_s(": already 100% factory stock\n");
        sys_unlink(bak1);
        sys_unlink(bak2);
        return 0;
    }
    const char *bak = NULL;
    uint8_t bsha[32];
    if (read_all(bak1, g_buf, sizeof(g_buf)) == (int64_t)exp_len &&
        (sha256_compute(g_buf, exp_len, bsha), eq_bytes(bsha, exp_sha, 32))) {
        bak = bak1;
    } else if (read_all(bak2, g_buf, sizeof(g_buf)) == (int64_t)exp_len &&
               (sha256_compute(g_buf, exp_len, bsha), eq_bytes(bsha, exp_sha, 32))) {
        bak = bak2;
    } else {
        out_s("!! WARN: "); out_s(label); out_s(" non-stock and no verified backup found\n");
        return -1;
    }
    out_s(label); out_s(": restoring 100% factory stock from "); out_s(bak); out_s("\n");
    if (write_all_sync(tmp, g_buf, exp_len, 0755) != 0 || rename(tmp, dst) != 0) {
        sys_unlink(tmp);
        out_s("!! ERROR: failed restoring "); out_s(label); out_s("\n");
        return -2;
    }
    if (read_all(dst, g_verify, sizeof(g_verify)) != (int64_t)exp_len ||
        (sha256_compute(g_verify, exp_len, sha), !eq_bytes(sha, exp_sha, 32))) {
        out_s("!! ERROR: restored "); out_s(label); out_s(" SHA mismatch\n");
        return -3;
    }
    sys_unlink(bak1);
    sys_unlink(bak2);
    out_s(label); out_s(": restored stock sha256="); out_sha(sha); out_s("\n");
    return 0;
}

#if !MODE_UNINSTALL
static void do_install(void) {
    out_s("readcheck 1 level 96\n");
    int64_t uid = sc6(NR_geteuid, 0, 0, 0, 0, 0, 0);
    out_s("euid "); out_dec(uid); out_s("\n");
    out_s("== FX3 7.02 Hibernation-Safe Permanent Open-Gate Installer (/setting/opengated + 503B in-place startBTCore.sh) ==\n");

    if (uid != 0) { out_s("!! ABORT: not root\n"); return; }

    /* Drop stale nflasha5 dentry/inode cache BEFORE inspecting /usr! */
    drop_caches();

    /* Stop any previously-running /setting/opengated so next wake starts the new binary cleanly */
    (void)system("/bin/busybox killall opengated 2>/dev/null");

    /* Step 1: Decompress & SHA-verify opengated in RAM, then write /setting/opengated & run LIVE SELF-CHECK! */
    sys_unlink(DAEMON_SELFCHECK);
    uint8_t ssha[32];
    int64_t dn = lzss_decompress(OG_DAEMON_LZSS, OG_DAEMON_LZSS_LEN, g_buf, sizeof(g_buf));
    if (dn != (int64_t)OG_DAEMON_LEN ||
        (sha256_compute(g_buf, OG_DAEMON_LEN, ssha), !eq_bytes(ssha, OG_DAEMON_SHA256, 32))) {
        out_s("!! ABORT: opengated LZSS decompress/SHA mismatch\n");
        return;
    }
    if (write_all_sync(DAEMON_TMP, g_buf, OG_DAEMON_LEN, 0755) != 0 ||
        rename(DAEMON_TMP, DAEMON_PATH) != 0) {
        sys_unlink(DAEMON_TMP);
        out_s("!! ABORT: failed writing /setting/opengated\n");
        return;
    }
    int64_t sn = read_all(DAEMON_PATH, g_verify, sizeof(g_verify));
    if (sn != (int64_t)OG_DAEMON_LEN ||
        (sha256_compute(g_verify, OG_DAEMON_LEN, ssha), !eq_bytes(ssha, OG_DAEMON_SHA256, 32))) {
        out_s("!! ABORT: /setting/opengated SHA mismatch\n");
        sys_unlink(DAEMON_PATH);
        return;
    }
    out_s("/setting/opengated written & verified: bytes="); out_dec(sn); out_s(" sha256="); out_sha(ssha); out_s("\n");

    int sc_rc = system(DAEMON_PATH " --self-check");
    out_s("--- live /setting/opengated --self-check (system_rc="); out_dec(sc_rc); out_s(") ---\n");
    int64_t cn = -1;
    int sc_pass = 0;
    for (int w = 0; w < 25; w++) {
        cn = read_all(DAEMON_SELFCHECK, g_verify, sizeof(g_verify) - 1);
        if (cn > 0) {
            g_verify[cn] = '\0';
            static const char pass_tok[] = "SELF_CHECK_PASS=1";
            uint64_t tlen = sizeof(pass_tok) - 1u;
            for (uint64_t i = 0; i + tlen <= (uint64_t)cn; i++) {
                if (eq_bytes(g_verify + i, (const uint8_t *)pass_tok, tlen)) { sc_pass = 1; break; }
            }
            if (sc_pass) break;
        }
        usleep(100000u);
    }
    if (cn > 0) out_raw((const char *)g_verify, (uint64_t)cn);
    else out_s("(no selfcheck log)\n");
    out_s("--- end self-check ---\n");
    sys_unlink(DAEMON_SELFCHECK);

    if (!sc_pass) {
        out_s("!! ABORT: LIVE /setting/opengated SELF-CHECK FAILED (0 writes to /usr!)\n");
        sys_unlink(DAEMON_PATH);
        return;
    }
    out_s("LIVE_SELFCHECK_GATE: PASS (executed from /setting + all 7 subsystems + C1 0x66 + Tally -1 verified!)\n");

static const uint8_t SHA_BT_PREV_PATCHED[32] = {
    0x5d,0x35,0x15,0x73,0xfa,0x20,0xfd,0x3f,0xef,0x39,0xef,0x4d,0x17,0x04,0xc5,0x6a,
    0x5b,0x86,0x6e,0xa0,0x2f,0x11,0xf5,0xf5,0xde,0x6e,0x29,0x88,0xba,0xf9,0xa9,0xd4
};

    /* Step 2: Check /usr/bin/startBTCore.sh is exact 503-byte stock or exact 503-byte in-place patched */
    int64_t bn = read_all(BT_PATH, g_bt_buf, sizeof(g_bt_buf));
    if (bn != (int64_t)BT_STOCK_SIZE) {
        out_s("!! ABORT: /usr/bin/startBTCore.sh unexpected size="); out_dec(bn); out_s("\n");
        return;
    }
    uint8_t bsha[32];
    sha256_compute(g_bt_buf, BT_STOCK_SIZE, bsha);
    out_s("cur_bt_sha256="); out_sha(bsha); out_s("\n");
    int bt_is_stock   = eq_bytes(bsha, SHA_BT_STOCK, 32);
    int bt_is_patched = eq_bytes(bsha, OG_BT_INPLACE_SHA256, 32) || eq_bytes(bsha, SHA_BT_PREV_PATCHED, 32);
    if (!bt_is_stock && !bt_is_patched) {
        out_s("!! ABORT: /usr/bin/startBTCore.sh SHA mismatch (0 writes to /usr)\n");
        return;
    }

    /* Clean old vfat /tmp files from previous build */
    sys_unlink("/tmp/opengated.lock");
    sys_unlink("/tmp/opengated_status.txt");

    /* Step 3: Remount /usr RW */
    int64_t mr = sys_remount("/usr", MS_REMOUNT);
    out_s("remount /usr RW rc="); out_dec(mr); out_s("\n");
    if (mr != 0) { out_s("!! ABORT: cannot remount /usr RW\n"); return; }

    /* Step 4: Restore earlier /usr edits back to 100% factory stock (zero extra files on /usr!) */
    (void)restore_stock_file(IMDB_PATH,  IMDB_TMP,  IMDB_BAK_USR,  IMDB_BAK_SET,  IMDB_SIZE,        SHA_IMDB_STOCK,  "libIMDB.so");
    (void)restore_stock_file(FSERR_PATH, FSERR_TMP, FSERR_BAK_USR, FSERR_BAK_SET, FSERR_STOCK_SIZE, SHA_FSERR_STOCK, "fserr.sh");
    (void)restore_stock_file(GFP_PATH,   GFP_TMP,   GFP_BAK_USR,   GFP_BAK_SET,   GFP_STOCK_SIZE,   SHA_GFP_STOCK,   "get_finger_print.sh");
    sys_unlink(OLD_OG_SO);
    sys_unlink(OLD_OG_DAEMON);

    /* Step 5: Save verified stock startBTCore.sh backup on /setting (NOT /usr!) */
    if (bt_is_stock) {
        if (write_all_sync(BT_BAK_SET, g_bt_buf, BT_STOCK_SIZE, 0644) != 0) {
            out_s("!! ABORT: failed writing /setting/startBTCore.sh.stock\n");
            goto remount_ro;
        }
        uint8_t ksha[32];
        if (read_all(BT_BAK_SET, g_verify, sizeof(g_verify)) != (int64_t)BT_STOCK_SIZE ||
            (sha256_compute(g_verify, BT_STOCK_SIZE, ksha), !eq_bytes(ksha, SHA_BT_STOCK, 32))) {
            out_s("!! ABORT: /setting/startBTCore.sh.stock verify failed\n");
            goto remount_ro;
        }
        out_s("backup: verified stock startBTCore.sh saved to /setting/startBTCore.sh.stock\n");
    }

    /* Step 6: Overwrite /usr/bin/startBTCore.sh STRICTLY IN-PLACE (same inode, same block, exact 503 bytes!) */
    if (!bt_is_patched) {
        if (write_inplace_sync(BT_PATH, OG_BT_INPLACE, OG_BT_INPLACE_LEN) != 0) {
            out_s("!! ABORT: in-place write to /usr/bin/startBTCore.sh failed\n");
            goto remount_ro;
        }
    }
    sys_sync();
    drop_caches();

    uint8_t fin_bt[32];
    if (read_all(BT_PATH, g_verify, sizeof(g_verify)) != (int64_t)BT_STOCK_SIZE ||
        (sha256_compute(g_verify, BT_STOCK_SIZE, fin_bt),
         (!eq_bytes(fin_bt, OG_BT_INPLACE_SHA256, 32) && !eq_bytes(fin_bt, SHA_BT_PREV_PATCHED, 32)))) {
        out_s("!! ERROR: final in-place startBTCore.sh SHA-256 verification failed!\n");
        goto remount_ro;
    }
    out_s("final_bt_inplace_sha256="); out_sha(fin_bt); out_s("\n");
    out_s("OUTCOME: PERMANENT_INSTALL_DONE\n");
    blink_tally(2);

remount_ro:
    sys_sync();
    int64_t ro = sys_remount("/usr", MS_REMOUNT | MS_RDONLY);
    out_s("remount /usr RO rc="); out_dec(ro); out_s("\n");
}
#else
static void do_uninstall(void) {
    out_s("readcheck 1 level 97\n");
    int64_t uid = sc6(NR_geteuid, 0, 0, 0, 0, 0, 0);
    out_s("euid "); out_dec(uid); out_s("\n");
    out_s("== FX3 7.02 Guarded Permanent Open-Gate Uninstaller ==\n");

    if (uid != 0) { out_s("!! ABORT: not root\n"); return; }

    (void)system("/bin/busybox killall opengated 2>/dev/null");
    drop_caches();
    int64_t mr = sys_remount("/usr", MS_REMOUNT);
    out_s("remount /usr RW rc="); out_dec(mr); out_s("\n");
    if (mr != 0) { out_s("!! ABORT: cannot remount /usr RW\n"); return; }

    /* 1. Restore /usr/bin/startBTCore.sh STRICTLY IN-PLACE back to exact 503-byte factory stock */
    int64_t bn = read_all(BT_PATH, g_buf, sizeof(g_buf));
    uint8_t bsha[32];
    int bt_stock = (bn == (int64_t)BT_STOCK_SIZE) &&
                   (sha256_compute(g_buf, BT_STOCK_SIZE, bsha), eq_bytes(bsha, SHA_BT_STOCK, 32));
    if (!bt_stock) {
        uint8_t ksha[32];
        if (read_all(BT_BAK_SET, g_buf, sizeof(g_buf)) != (int64_t)BT_STOCK_SIZE ||
            (sha256_compute(g_buf, BT_STOCK_SIZE, ksha), !eq_bytes(ksha, SHA_BT_STOCK, 32))) {
            out_s("!! ABORT: no verified stock /setting/startBTCore.sh.stock backup found\n");
            goto remount_ro;
        }
        out_s("restoring stock startBTCore.sh IN-PLACE from /setting/startBTCore.sh.stock\n");
        if (write_inplace_sync(BT_PATH, g_buf, BT_STOCK_SIZE) != 0) {
            out_s("!! ABORT: in-place restore of startBTCore.sh failed\n");
            goto remount_ro;
        }
    }

    /* 2. Ensure libIMDB.so, fserr.sh, get_finger_print.sh are all 100% factory stock */
    (void)restore_stock_file(IMDB_PATH,  IMDB_TMP,  IMDB_BAK_USR,  IMDB_BAK_SET,  IMDB_SIZE,        SHA_IMDB_STOCK,  "libIMDB.so");
    (void)restore_stock_file(FSERR_PATH, FSERR_TMP, FSERR_BAK_USR, FSERR_BAK_SET, FSERR_STOCK_SIZE, SHA_FSERR_STOCK, "fserr.sh");
    (void)restore_stock_file(GFP_PATH,   GFP_TMP,   GFP_BAK_USR,   GFP_BAK_SET,   GFP_STOCK_SIZE,   SHA_GFP_STOCK,   "get_finger_print.sh");

    sys_unlink(DAEMON_PATH);
    sys_unlink(DAEMON_TMP);
    sys_unlink(BT_BAK_SET);
    sys_unlink(OLD_OG_SO);
    sys_unlink(OLD_OG_DAEMON);
    sys_unlink(OG_PERSIST_PATH);
    sys_unlink("/setting/open_gate_dsq.dat");
    sys_unlink("/setting/opengate_boot.rle");
    sys_unlink("/tmp/opengated.lock");
    sys_unlink("/tmp/opengated_status.txt");
    sys_sync();
    drop_caches();

    uint8_t fin_b[32], fin_i[32];
    int ok_b = (read_all(BT_PATH, g_verify, sizeof(g_verify)) == (int64_t)BT_STOCK_SIZE) &&
               (sha256_compute(g_verify, BT_STOCK_SIZE, fin_b), eq_bytes(fin_b, SHA_BT_STOCK, 32));
    int ok_i = (read_all(IMDB_PATH, g_verify, sizeof(g_verify)) == (int64_t)IMDB_SIZE) &&
               (sha256_compute(g_verify, IMDB_SIZE, fin_i), eq_bytes(fin_i, SHA_IMDB_STOCK, 32));
    if (!ok_b || !ok_i) {
        out_s("!! ERROR: final stock verification failed\n");
        goto remount_ro;
    }
    out_s("final_bt_sha256="); out_sha(fin_b); out_s("\n");
    out_s("final_libIMDB_sha256="); out_sha(fin_i); out_s("\n");
    out_s("OUTCOME: PERMANENT_UNINSTALL_DONE (100% stock)\n");
    blink_tally(1);

remount_ro:
    sys_sync();
    int64_t ro = sys_remount("/usr", MS_REMOUNT | MS_RDONLY);
    out_s("remount /usr RO rc="); out_dec(ro); out_s("\n");
}
#endif

#ifndef HOST_SHA_TEST
static void run_main(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd;
    g_tot = 0;
#if !MODE_UNINSTALL
    do_install();
#else
    do_uninstall();
#endif
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd);
    g_fd = -1;
}

__attribute__((constructor))
static void deploy_ctor(void) {
    run_main();
}
#else
#include <stdio.h>
int main(int argc, char **argv) {
    if (argc < 2) return 1;
#if !MODE_UNINSTALL
    /* Verify freestanding C LZSS decompressor reproduces OG_DAEMON_SHA256 bit-for-bit on every build! */
    uint8_t ld[32];
    int64_t dn = lzss_decompress(OG_DAEMON_LZSS, OG_DAEMON_LZSS_LEN, g_verify, sizeof(g_verify));
    if (dn != (int64_t)OG_DAEMON_LEN) return 3;
    sha256_compute(g_verify, OG_DAEMON_LEN, ld);
    if (!eq_bytes(ld, OG_DAEMON_SHA256, 32)) return 4;
#endif
    int64_t n = read_all(argv[1], g_buf, sizeof(g_buf));
    if (n < 0) return 2;
    uint8_t d[32];
    sha256_compute(g_buf, (uint64_t)n, d);
    for (int i = 0; i < 32; i++) printf("%02x", d[i]);
    printf("\n");
    return 0;
}
#endif
