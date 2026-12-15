/* Zero-flash RAM-only USB launcher for Sony ILME-FX3 (Ver. 7.02) DOOM.
 *
 * - Writes ZERO bytes to /usr or /setting flash.
 * - Extracts embedded standalone AArch64 FAT32/exFAT reader (`fx3_sd_extract`) into pure-RAM
 *   /tmp_wbshd/fx3_sd_extract (tmpfs, exec-capable), verifies byte count, and directly execs it
 *   in a detached double-forked background process (no /bin/sh dependency!).
 * - fx3_sd_extract reads DOOM_FX3 + DOOM1.WAD directly from raw /dev/mmc* or /dev/sxs* (FAT32
 *   or exFAT, MBR or GPT) into /tmp_wbshd/ RAM, then launches DOOM on the FX3 flip-out LCD!
 */
#include <stdint.h>
#include <stddef.h>
#include "sd_extract_payload.h"

#define RESULT_PATH    "/tmp_wbshd/readcheck_result.txt"
#define EXTRACT_BIN    "/tmp_wbshd/fx3_sd_extract"
#define DOOM_LOG_PATH  "/tmp_wbshd/doom_fx3.log"

#define O_RDONLY       0
#define O_WRONLY       1
#define O_CREAT        0x40
#define O_EXCL         0x80
#define O_TRUNC        0x200
#define F_NEW          (O_WRONLY | O_CREAT | O_EXCL)

#define NR_unlinkat    35
#define NR_fchmodat    53
#define NR_geteuid     175
#define AT_FDCWD       (-100)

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

static void dump_prev_log(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    out_s("--- prev log ("); out_s(path); out_s(") ---\n");
    char buf[1024];
    int total = 0;
    while (total < 4096) {
        int64_t r = read(fd, buf, sizeof(buf));
        if (r <= 0) break;
        out_raw(buf, (uint64_t)r);
        total += (int)r;
    }
    close(fd);
    out_s("\n--- end prev log ---\n");
}

static int stage_extractor(void) {
    sys_unlink(EXTRACT_BIN);
    int fd = open(EXTRACT_BIN, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) return -1;
    uint64_t off = 0;
    while (off < SD_EXTRACT_LEN) {
        int64_t w = write(fd, SD_EXTRACT_PAYLOAD + off, SD_EXTRACT_LEN - off);
        if (w <= 0) { close(fd); sys_unlink(EXTRACT_BIN); return -2; }
        off += (uint64_t)w;
    }
    close(fd);
    (void)sys_chmod(EXTRACT_BIN, 0755);
    return 0;
}

static int spawn_extractor(void) {
    int p1 = fork();
    if (p1 < 0) return -1;
    if (p1 > 0) return 0;
    (void)setsid();
    int p2 = fork();
    if (p2 != 0) _exit(0);

    int dn = open("/dev/null", O_RDONLY);
    if (dn >= 0) { dup2(dn, 0); if (dn > 2) close(dn); }
    int lf = open(DOOM_LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
    for (int fd = 3; fd < 64; fd++) close(fd);

    execl(EXTRACT_BIN, "fx3_sd_extract", "--out-dir", "/tmp_wbshd", "--wait", "90", (char *)0);
    _exit(127);
    return -1;
}

static void run_doom_loader(void) {
    g_fd = open(RESULT_PATH, F_NEW, 0600);
    if (g_fd < 0) return;
    g_tot = 0;

    out_s("readcheck 1 level 95\n");
    int64_t uid = sc6(NR_geteuid, 0, 0, 0, 0, 0, 0);
    out_s("euid "); out_dec(uid); out_s("\n");
    out_s("== FX3 7.02 RAM-Only DOOM Launcher v2 (FAT32+exFAT raw reader, 0 flash writes) ==\n");
    if (uid != 0) { out_s("!! ABORT: not root\n"); goto done; }

    dump_prev_log(DOOM_LOG_PATH);

    int st = stage_extractor();
    out_s("stage_extractor bytes="); out_dec(SD_EXTRACT_LEN); out_s(" rc="); out_dec(st); out_s("\n");
    if (st != 0) { out_s("!! ABORT: stage failed\n"); goto done; }

    int rc = spawn_extractor();
    out_s("spawn_extractor rc="); out_dec(rc); out_s("\n");
    if (rc != 0) { out_s("!! ABORT: fork failed\n"); goto done; }

    out_s("NEXT: Unplug USB cable! FAT32/exFAT reader will extract DOOM_FX3 + DOOM1.WAD to RAM and launch DOOM.\n");
    out_s("CONTROLS: D-Pad=Move/Turn  Zoom W/T=Strafe  REC/Shutter=Fire  Center/Fn=Use  MENU=Esc  C1=Wpn  C2=Map  Hold DEL=Exit\n");
    out_s("OUTCOME: DOOM_ARMED\n");

done:
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd);
    g_fd = -1;
}

__attribute__((constructor))
static void doom_loader_ctor(void) { run_doom_loader(); }
