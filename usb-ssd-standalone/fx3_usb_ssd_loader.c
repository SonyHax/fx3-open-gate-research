/* Zero-flash RAM-only USB launcher for Sony ILME-FX3 (Ver. 7.02) USB-C 3.0 Host SSD Probe.
 *
 * - Writes ZERO bytes to /usr or /setting flash.
 * - If /tmp_wbshd/usb_ssd_probe.log exists from a previous run (camera stayed powered on),
 *   dumps the full log (up to 24 KB) into readcheck_result.txt so Mac displays the SSD report!
 * - Stages embedded AArch64 fx3_usb_ssd_probe into pure-RAM /tmp_wbshd/ and double-forks it.
 */
#include <stdint.h>
#include <stddef.h>
#include "usb_ssd_payload.h"

#define RESULT_PATH  "/tmp_wbshd/readcheck_result.txt"
#define PROBE_BIN    "/tmp_wbshd/fx3_usb_ssd_probe"
#define PROBE_LOG    "/tmp_wbshd/usb_ssd_probe.log"

#define O_RDONLY     0
#define O_WRONLY     1
#define O_CREAT      0x40
#define O_EXCL       0x80
#define O_TRUNC      0x200
#define F_NEW        (O_WRONLY | O_CREAT | O_EXCL)

#define NR_unlinkat  35
#define NR_fchmodat  53
#define NR_geteuid   175
#define AT_FDCWD     (-100)

extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern int     fork(void);
extern int     setsid(void);
extern void    _exit(int status);
extern int     execl(const char *path, const char *arg, ...);
extern int     dup2(int oldfd, int newfd);

static int64_t sc6(int64_t nr, int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t a4, int64_t a5) {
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

static void    sys_unlink(const char *p)           { (void)sc6(NR_unlinkat, AT_FDCWD, (int64_t)p, 0, 0, 0, 0); }
static int64_t sys_chmod(const char *p, uint32_t m){ return sc6(NR_fchmodat, AT_FDCWD, (int64_t)p, (int64_t)m, 0, 0, 0); }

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

static int dump_prev_log(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    out_s("--- PREV USB-C SSD PROBE LOG ---\n");
    char buf[1024];
    int total = 0;
    while (total < 24576) {
        int64_t r = read(fd, buf, sizeof(buf));
        if (r <= 0) break;
        out_raw(buf, (uint64_t)r);
        total += (int)r;
    }
    close(fd);
    out_s("\n--- END PREV USB-C SSD PROBE LOG ---\n");
    return (total > 0);
}

static int stage_probe(void) {
    sys_unlink(PROBE_BIN);
    int fd = open(PROBE_BIN, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) return -1;
    uint64_t off = 0;
    while (off < USB_SSD_PROBE_LEN) {
        int64_t w = write(fd, USB_SSD_PROBE_PAYLOAD + off, USB_SSD_PROBE_LEN - off);
        if (w <= 0) { close(fd); sys_unlink(PROBE_BIN); return -2; }
        off += (uint64_t)w;
    }
    close(fd);
    (void)sys_chmod(PROBE_BIN, 0755);
    return 0;
}

static int spawn_probe(void) {
    int p1 = fork();
    if (p1 < 0) return -1;
    if (p1 > 0) return 0;
    (void)setsid();
    int p2 = fork();
    if (p2 != 0) _exit(0);

    int dn = open("/dev/null", O_RDONLY);
    if (dn >= 0) { dup2(dn, 0); if (dn > 2) close(dn); }
    int lf = open(PROBE_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
    for (int fd = 3; fd < 64; fd++) close(fd);

    execl(PROBE_BIN, "fx3_usb_ssd_probe", (char *)0);
    _exit(127);
    return -1;
}

static void run_loader(void) {
    g_fd = open(RESULT_PATH, F_NEW, 0600);
    if (g_fd < 0) return;
    g_tot = 0;

    out_s("readcheck 1 level 95\n");
    int64_t uid = sc6(NR_geteuid, 0, 0, 0, 0, 0, 0);
    out_s("euid "); out_dec(uid); out_s("\n");
    out_s("== FX3 7.02 RAM-Only USB-C 3.0 Host SSD Probe Launcher (0 flash writes) ==\n");
    if (uid != 0) { out_s("!! ABORT: not root\n"); goto done; }

    int had_log = dump_prev_log(PROBE_LOG);
    if (had_log) {
        /* Keep log cleared after fetching so user can re-run cleanly if desired */
        sys_unlink(PROBE_LOG);
        out_s("OUTCOME: USB_SSD_LOG_FETCHED\n");
        goto done;
    }

    int st = stage_probe();
    out_s("stage_probe bytes="); out_dec(USB_SSD_PROBE_LEN); out_s(" rc="); out_dec(st); out_s("\n");
    if (st != 0) { out_s("!! ABORT: stage failed\n"); goto done; }

    int rc = spawn_probe();
    out_s("spawn_probe rc="); out_dec(rc); out_s("\n");
    if (rc != 0) { out_s("!! ABORT: fork failed\n"); goto done; }

    out_s("NEXT: 1) Unplug Mac USB-C. 2) Wait for slow-blinking Red Tally LED (~6s), then plug in USB-C SSD!\n");
    out_s("      3) Solid Red = SSD found & benchmarking. 3 fast blinks = done -> replug Mac & rerun to fetch full report!\n");
    out_s("OUTCOME: USB_SSD_PROBE_ARMED\n");

done:
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd);
    g_fd = -1;
}

__attribute__((constructor))
static void usb_ssd_loader_ctor(void) { run_loader(); }
