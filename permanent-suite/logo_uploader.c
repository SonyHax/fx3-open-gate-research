/* Standalone Sony ILME-FX3 (Ver. 7.02) Boot Logo Uploader / Clearer.
 * Writes ONLY /setting/opengate_boot.rle (atomic write + fsync + byte-exact readback).
 * ZERO writes to /usr, ZERO modifications to any Sony file.
 */
#include <stdint.h>
#include <stddef.h>

#ifndef CLEAR_LOGO
#define CLEAR_LOGO 0
#endif

#if !CLEAR_LOGO
#include "logo_payload.h"
#endif

#define RESULT_PATH "/tmp_wbshd/readcheck_result.txt"
#define LOGO_PATH   "/setting/opengate_boot.rle"
#define LOGO_TMP    "/setting/opengate_boot.rle.tmp"

#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT  0x40
#define O_EXCL   0x80
#define O_TRUNC  0x200
#define F_NEW    (O_WRONLY | O_CREAT | O_EXCL)

#define NR_unlinkat 35
#define NR_geteuid  175
#define AT_FDCWD    (-100)

extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern int     fsync(int fd);
extern int     rename(const char *oldpath, const char *newpath);

static inline int64_t sc6(int64_t nr, int64_t a0, int64_t a1, int64_t a2,
                          int64_t a3, int64_t a4, int64_t a5) {
    register int64_t x8 __asm__("x8") = nr;
    register int64_t x0 __asm__("x0") = a0;
    register int64_t x1 __asm__("x1") = a1;
    register int64_t x2 __asm__("x2") = a2;
    register int64_t x3 __asm__("x3") = a3;
    register int64_t x4 __asm__("x4") = a4;
    register int64_t x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0"
        : "+r"(x0)
        : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
        : "memory", "cc");
    return x0;
}

static void sys_unlink(const char *p) { (void)sc6(NR_unlinkat, AT_FDCWD, (int64_t)p, 0, 0, 0, 0); }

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

#if !CLEAR_LOGO
static uint8_t g_verify[65536];
#endif

static void run_logo(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd;
    g_tot = 0;

    out_s("readcheck 1 level 95\n");
    int64_t uid = sc6(NR_geteuid, 0, 0, 0, 0, 0, 0);
    out_s("euid "); out_dec(uid); out_s("\n");
    if (uid != 0) { out_s("!! ABORT: not root\n"); goto done; }

#if CLEAR_LOGO
    sys_unlink(LOGO_TMP);
    sys_unlink(LOGO_PATH);
    out_s("LOGO_CLEARED: /setting/opengate_boot.rle removed (0 writes to /usr)\n");
    out_s("OUTCOME: LOGO_DONE\n");
#else
    out_s("== FX3 7.02 Custom Boot Logo Upload (/setting/opengate_boot.rle) ==\n");
    if (LOGO_PAYLOAD_LEN == 0u || LOGO_PAYLOAD_LEN > sizeof(g_verify)) {
        out_s("!! ABORT: invalid payload length\n");
        goto done;
    }
    int wfd = open(LOGO_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (wfd < 0) { out_s("!! ABORT: open tmp failed\n"); goto done; }
    uint64_t pos = 0;
    while (pos < LOGO_PAYLOAD_LEN) {
        int64_t w = write(wfd, LOGO_PAYLOAD + pos, LOGO_PAYLOAD_LEN - pos);
        if (w <= 0) { close(wfd); sys_unlink(LOGO_TMP); out_s("!! ABORT: write failed\n"); goto done; }
        pos += (uint64_t)w;
    }
    if (fsync(wfd) != 0) { close(wfd); sys_unlink(LOGO_TMP); out_s("!! ABORT: fsync failed\n"); goto done; }
    close(wfd);
    if (rename(LOGO_TMP, LOGO_PATH) != 0) {
        sys_unlink(LOGO_TMP);
        out_s("!! ABORT: rename failed\n");
        goto done;
    }

    int rfd = open(LOGO_PATH, O_RDONLY);
    if (rfd < 0) { out_s("!! ABORT: verify open failed\n"); goto done; }
    uint64_t got = 0;
    while (got < LOGO_PAYLOAD_LEN) {
        int64_t r = read(rfd, g_verify + got, LOGO_PAYLOAD_LEN - got);
        if (r <= 0) break;
        got += (uint64_t)r;
    }
    close(rfd);
    int ok = (got == LOGO_PAYLOAD_LEN);
    for (uint64_t i = 0; ok && i < LOGO_PAYLOAD_LEN; i++) {
        if (g_verify[i] != LOGO_PAYLOAD[i]) ok = 0;
    }
    if (!ok) {
        sys_unlink(LOGO_PATH);
        out_s("!! ABORT: readback mismatch (removed partial file)\n");
        goto done;
    }
    out_s("LOGO_INSTALLED: /setting/opengate_boot.rle bytes="); out_dec((int64_t)LOGO_PAYLOAD_LEN); out_s(" (verified, 0 writes to /usr)\n");
    out_s("OUTCOME: LOGO_DONE\n");
#endif

done:
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd);
    g_fd = -1;
}

__attribute__((constructor))
static void logo_ctor(void) { run_logo(); }
