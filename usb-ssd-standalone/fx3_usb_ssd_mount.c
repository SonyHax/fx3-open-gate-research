/* Sony ILME-FX3 (Ver. 7.02) Phase 2 — RAM-Only Native USB-C 3.0 SSD Recording (Slot 2)
 *
 * ZERO FLASH WRITES (/usr and /setting untouched; power-cycle reverts 100% to factory stock).
 * ZERO /dev node races & ZERO writes to dummy SD card:
 *   - Dynamically reads im.elf's live InfraMediaConfig slot table to identify the EXACT
 *     Slot 2 SD device path (e.g. /dev/mmcc on FX3 7.02, while leaving Slot 1 untouched!).
 *   - Redirects ONLY Slot 2's rootdev/devinfo entries in libInfraMediaCommon.so RAM to
 *     mcmn_drv_scsi_mount / mcmn_drv_scsi_open.
 *   - Byte-verified 5-instruction RAM patch inside mcmn_drv_scsi_open:
 *       +0x3e564: adrp x22, 0x4e000         (direct pointer to "/dev/sda" in .rodata!)
 *       +0x3e570: add  x22, x22, #0x97      (open64("/dev/sda") — NEVER touches Slot 2 SD!)
 *       +0x3e6f8: mov  x0, #0x100000        (1 MB DMA unit — 146.5 MB/s proven!)
 *       +0x3e708: mov  w1, #0x2d0           (V90 = 720 Mbps — unlocks 600M All-I / Open Gate!)
 *       +0x3e730: mov  w0, #0x8202          (SDXC > 32 GB — native Slot 2 match!)
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <time.h>
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <sys/uio.h>
#include <elf.h>
#include <linux/fs.h>

#ifndef PTRACE_O_TRACESYSGOOD
#define PTRACE_O_TRACESYSGOOD 1
#endif
#ifndef NT_PRSTATUS
#define NT_PRSTATUS 1
#endif
#ifndef PTRACE_GETREGSET
#define PTRACE_GETREGSET 0x4204
#define PTRACE_SETREGSET 0x4205
#endif
#ifndef __NR_ioctl
#define __NR_ioctl 29
#endif

struct fx3_aarch64_regs {
    uint64_t regs[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t pstate;
};

#define FX3_OSAL_TALLY_LED        0x807e002fu
#define FX3_LIBOBJ_GRM_PTR_OFF    0x002ce528ULL
#define FX3_OSD_W                 640u
#define FX3_OSD_H                 480u
#define FX3_OSD_PIXELS            (FX3_OSD_W * FX3_OSD_H)
#define FX3_OSD_BYTES             (FX3_OSD_PIXELS * 2u)

#define USB_PWR_CTRL_PATH \
    "/sys/devices/platform/soc/f1080000.usbs/f10c0000.usb/power/control"

/* Verified FX3 7.02 ioctls */
#define OTGCORE_IOCTL_STOP        0xe304UL
#define OTGCORE_IOCTL_START_HOST  0xe306UL
#define OTGCORE_IOCTL_SET_SPEED   0x4001e30cUL
#define BUSPWR_IOCTL_SET_ROLE     0xf20dUL     /* 1 = default/sink, 2 = SOURCE/DFP (5V/900mA) */

/* Verified FX3 7.02 libInfraMediaConfig.so singleton offset */
#define MCFG_SINGLETON_PTR_OFF    0x0001c478ULL /* InfraMediaConfigMcmd::mp_infraIns */

/* Verified FX3 7.02 libInfraMediaCommon.so offsets */
#define MCMN_DEVINFO_PTR_OFF      0x00072520ULL
#define MCMN_DEVINFO_CNT_OFF      0x0007250cULL
#define MCMN_ROOTDEV_PTR_OFF      0x00072538ULL
#define MCMN_ROOTDEV_CNT_OFF      0x00072518ULL

#define MCMN_FN_SCSI_OPEN_OFF     0x0003e4f8ULL
#define MCMN_FN_SCSI_MOUNT_OFF    0x0003e830ULL
#define MCMN_FN_SCSI_REJECT_OFF   0x0003e8acULL

/* Byte-verified 5-instruction RAM patch inside mcmn_drv_scsi_open */
#define MCMN_PATCH_ADRP_OFF       0x0003e564ULL /* ldr x0,[x19,#0x68] -> adrp x22, 0x4e000 */
#define MCMN_PATCH_ADRP_ORIG      0xf9403660u
#define MCMN_PATCH_ADRP_NEW       0x90000096u

#define MCMN_PATCH_ADD_OFF        0x0003e570ULL /* ldr x22,[x0]       -> add x22, x22, #0x97 ("/dev/sda") */
#define MCMN_PATCH_ADD_ORIG       0xf9400016u
#define MCMN_PATCH_ADD_NEW        0x91025ed6u

#define MCMN_PATCH_XFER_OFF       0x0003e6f8ULL /* mov x0, #0x20000   -> mov x0, #0x100000 (1MB DMA) */
#define MCMN_PATCH_XFER_ORIG      0xd2a00040u
#define MCMN_PATCH_XFER_NEW       0xd2a00200u

#define MCMN_PATCH_SPD_OFF        0x0003e708ULL /* mov w1, #0x3       -> mov w1, #0x2d0 (V90 720M) */
#define MCMN_PATCH_SPD_ORIG       0x52800061u
#define MCMN_PATCH_SPD_NEW        0x52805a01u

#define MCMN_PATCH_TYPE_OFF       0x0003e730ULL /* mov w0, #0x8300    -> mov w0, #0x8202 (SDXC) */
#define MCMN_PATCH_TYPE_ORIG      0x52906000u
#define MCMN_PATCH_TYPE_NEW       0x52904040u

#define RGBA4444(r4, g4, b4, a4) \
    ((uint16_t)((((uint16_t)(r4) & 0xfu) << 12) | (((uint16_t)(g4) & 0xfu) << 8) | \
                (((uint16_t)(b4) & 0xfu) << 4) | ((uint16_t)(a4) & 0xfu)))

#define COL_BG      RGBA4444(0x0, 0x0, 0x1, 0xf)
#define COL_HDR_BG  RGBA4444(0x1, 0x3, 0x2, 0xf)
#define COL_WHITE   RGBA4444(0xf, 0xf, 0xf, 0xf)
#define COL_GREEN   RGBA4444(0x3, 0xf, 0x5, 0xf)
#define COL_AMBER   RGBA4444(0xf, 0xc, 0x2, 0xf)
#define COL_RED     RGBA4444(0xf, 0x3, 0x3, 0xf)
#define COL_CYAN    RGBA4444(0x4, 0xe, 0xf, 0xf)

/* ======================== 5x7 uppercase bitmap font ======================== */
typedef struct { char ch; uint8_t r[7]; } glyph_t;
static const glyph_t g_font[] = {
    {'A',{0x0e,0x11,0x11,0x1f,0x11,0x11,0x11}}, {'B',{0x1e,0x11,0x11,0x1e,0x11,0x11,0x1e}},
    {'C',{0x0e,0x11,0x10,0x10,0x10,0x11,0x0e}}, {'D',{0x1e,0x11,0x11,0x11,0x11,0x11,0x1e}},
    {'E',{0x1f,0x10,0x10,0x1e,0x10,0x10,0x1f}}, {'F',{0x1f,0x10,0x10,0x1e,0x10,0x10,0x10}},
    {'G',{0x0e,0x11,0x10,0x17,0x11,0x11,0x0f}}, {'H',{0x11,0x11,0x11,0x1f,0x11,0x11,0x11}},
    {'I',{0x0e,0x04,0x04,0x04,0x04,0x04,0x0e}}, {'J',{0x07,0x02,0x02,0x02,0x12,0x12,0x0c}},
    {'K',{0x11,0x12,0x14,0x18,0x14,0x12,0x11}}, {'L',{0x10,0x10,0x10,0x10,0x10,0x10,0x1f}},
    {'M',{0x11,0x1b,0x15,0x15,0x11,0x11,0x11}}, {'N',{0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
    {'O',{0x0e,0x11,0x11,0x11,0x11,0x11,0x0e}}, {'P',{0x1e,0x11,0x11,0x1e,0x10,0x10,0x10}},
    {'Q',{0x0e,0x11,0x11,0x11,0x15,0x12,0x0d}}, {'R',{0x1e,0x11,0x11,0x1e,0x14,0x12,0x11}},
    {'S',{0x0f,0x10,0x10,0x0e,0x01,0x01,0x1e}}, {'T',{0x1f,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U',{0x11,0x11,0x11,0x11,0x11,0x11,0x0e}}, {'V',{0x11,0x11,0x11,0x11,0x11,0x0a,0x04}},
    {'W',{0x11,0x11,0x11,0x15,0x15,0x1b,0x11}}, {'X',{0x11,0x11,0x0a,0x04,0x0a,0x11,0x11}},
    {'Y',{0x11,0x11,0x0a,0x04,0x04,0x04,0x04}}, {'Z',{0x1f,0x01,0x02,0x04,0x08,0x10,0x1f}},
    {'0',{0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}}, {'1',{0x04,0x0c,0x04,0x04,0x04,0x04,0x0e}},
    {'2',{0x0e,0x11,0x01,0x02,0x04,0x08,0x1f}}, {'3',{0x1e,0x01,0x01,0x0e,0x01,0x01,0x1e}},
    {'4',{0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}}, {'5',{0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e}},
    {'6',{0x0e,0x10,0x1e,0x11,0x11,0x11,0x0e}}, {'7',{0x1f,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8',{0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}}, {'9',{0x0e,0x11,0x11,0x0f,0x01,0x02,0x1c}},
    {':',{0x00,0x04,0x04,0x00,0x04,0x04,0x00}}, {'/',{0x01,0x01,0x02,0x04,0x08,0x10,0x10}},
    {'-',{0x00,0x00,0x00,0x1f,0x00,0x00,0x00}}, {'.',{0x00,0x00,0x00,0x00,0x00,0x06,0x06}},
    {'[',{0x0e,0x08,0x08,0x08,0x08,0x08,0x0e}}, {']',{0x0e,0x02,0x02,0x02,0x02,0x02,0x0e}},
    {'(',{0x02,0x04,0x08,0x08,0x08,0x04,0x02}}, {')',{0x08,0x04,0x02,0x02,0x02,0x04,0x08}},
    {'=',{0x00,0x00,0x1f,0x00,0x1f,0x00,0x00}}, {'_',{0x00,0x00,0x00,0x00,0x00,0x00,0x1f}},
    {',',{0x00,0x00,0x00,0x00,0x04,0x04,0x08}}, {'!',{0x04,0x04,0x04,0x04,0x04,0x00,0x04}},
    {'>',{0x08,0x04,0x02,0x01,0x02,0x04,0x08}}, {' ',{0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
};

static const uint8_t *find_glyph(char c) {
    char u = (char)toupper((unsigned char)c);
    for (size_t i = 0; i < sizeof(g_font) / sizeof(g_font[0]); i++) {
        if (g_font[i].ch == u) return g_font[i].r;
    }
    return g_font[sizeof(g_font) / sizeof(g_font[0]) - 1].r;
}

static void draw_rect(uint16_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t col) {
    for (uint32_t yy = y; yy < y + h && yy < FX3_OSD_H; yy++) {
        uint16_t *row = fb + yy * FX3_OSD_W;
        for (uint32_t xx = x; xx < x + w && xx < FX3_OSD_W; xx++) row[xx] = col;
    }
}

static void draw_text(uint16_t *fb, uint32_t x, uint32_t y, const char *s, uint16_t col, uint32_t sc) {
    uint32_t cx = x;
    while (*s && cx + 5u * sc < FX3_OSD_W) {
        const uint8_t *rows = find_glyph(*s++);
        for (uint32_t r = 0; r < 7; r++) {
            uint8_t bits = rows[r];
            for (uint32_t c = 0; c < 5; c++) {
                if (bits & (1u << (4u - c))) {
                    for (uint32_t sy = 0; sy < sc; sy++) {
                        uint32_t py = y + r * sc + sy;
                        if (py >= FX3_OSD_H) continue;
                        for (uint32_t sx = 0; sx < sc; sx++) {
                            uint32_t px = cx + c * sc + sx;
                            if (px < FX3_OSD_W) fb[py * FX3_OSD_W + px] = col;
                        }
                    }
                }
            }
        }
        cx += 6u * sc;
    }
}

static inline void dcache_clean_range(const void *addr, size_t len) {
    uintptr_t p = (uintptr_t)addr & ~63UL;
    uintptr_t end = (uintptr_t)addr + len;
    while (p < end) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
        p += 64UL;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* ======================== DMM-Safe Live FX3 LCD Console ======================== */
#define CON_MAX_LINES 32
#define CON_LINE_LEN  104

static struct {
    int       im_pid;
    int       fd_im_rw;
    uint64_t  libobj_base;
    uint64_t  libmcmn_base;
    uint64_t  libmcfg_base;
    int       fd_mem;
    void     *map0;
    void     *map1;
    uint16_t *fb0;
    uint16_t *fb1;
    size_t    len0;
    size_t    len1;
    uint16_t *saved0;
    uint16_t *saved1;
    uint64_t  mapped_p0;
    uint64_t  mapped_p1;
    uint16_t  stage[2][FX3_OSD_PIXELS];
    volatile int front;
    volatile int running;
    int       thr_ok;
    pthread_t thr;
    pthread_mutex_t mtx;
    char      lines[CON_MAX_LINES][CON_LINE_LEN];
    uint16_t  colors[CON_MAX_LINES];
    int       nlines;
    char      status_bar[96];
} g_con;

static int im_read(uint64_t addr, void *buf, size_t n) {
    return (g_con.fd_im_rw >= 0 && pread(g_con.fd_im_rw, buf, n, (off_t)addr) == (ssize_t)n) ? 0 : -1;
}
static int im_write(uint64_t addr, const void *buf, size_t n) {
    return (g_con.fd_im_rw >= 0 && pwrite(g_con.fd_im_rw, buf, n, (off_t)addr) == (ssize_t)n) ? 0 : -1;
}
static int im_read_u16(uint64_t addr, uint16_t *out) { return im_read(addr, out, 2); }
static int im_read_u32(uint64_t addr, uint32_t *out) { return im_read(addr, out, 4); }
static int im_read_u64(uint64_t addr, uint64_t *out) { return im_read(addr, out, 8); }
static int im_write_u32(uint64_t addr, uint32_t v)   { return im_write(addr, &v, 4); }
static int im_write_u64(uint64_t addr, uint64_t v)   { return im_write(addr, &v, 8); }

static int read_grm_phys(uint64_t *out_p0, uint64_t *out_p1) {
    uint64_t grm = 0, scr = 0, sl0 = 0, sl1 = 0, p0 = 0, p1 = 0;
    if (im_read_u64(g_con.libobj_base + FX3_LIBOBJ_GRM_PTR_OFF, &grm) != 0 || grm < 0x10000ULL) return -1;
    if (im_read_u64(grm + 0x08ULL, &scr) != 0 || scr < 0x10000ULL) return -2;
    if (im_read_u64(scr + 0x60ULL, &sl0) == 0 && sl0 >= 0x10000ULL) (void)im_read_u64(sl0 + 0x18ULL, &p0);
    if (im_read_u64(scr + 0x68ULL, &sl1) == 0 && sl1 >= 0x10000ULL) (void)im_read_u64(sl1 + 0x18ULL, &p1);
    *out_p0 = p0; *out_p1 = p1;
    return (p0 >= 0x400000000ULL && p0 < 0x500000000ULL) ? 0 : -3;
}

static void *map_osd_phys(int mfd, uint64_t phys, uint16_t **out_fb, size_t *out_len) {
    if (phys < 0x400000000ULL || phys >= 0x500000000ULL) return NULL;
    uint64_t pbase = phys & ~0xFFFULL;
    uint64_t poff  = phys - pbase;
    size_t   mlen  = (size_t)((poff + FX3_OSD_BYTES + 0xFFFULL) & ~0xFFFULL);
    void *m = mmap(NULL, mlen, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, (off_t)pbase);
    if (m == MAP_FAILED) return NULL;
    *out_fb  = (uint16_t *)((uintptr_t)m + (uintptr_t)poff);
    *out_len = mlen;
    return m;
}

static void con_redraw_locked(void) {
    int back = g_con.front ^ 1;
    uint16_t *dst = g_con.stage[back];
    draw_rect(dst, 0, 0, FX3_OSD_W, FX3_OSD_H, COL_BG);
    draw_rect(dst, 0, 0, FX3_OSD_W, 34, COL_HDR_BG);
    draw_rect(dst, 0, 34, FX3_OSD_W, 2, COL_GREEN);
    draw_text(dst, 10, 10, "FX3 7.02 USB-C SSD RECORDER (SLOT 2)", COL_GREEN, 2);

    uint32_t y = 42;
    for (int i = 0; i < g_con.nlines && y + 12 < FX3_OSD_H - 28; i++) {
        draw_text(dst, 8, y, g_con.lines[i], g_con.colors[i], 1);
        y += 12;
    }

    draw_rect(dst, 0, FX3_OSD_H - 26, FX3_OSD_W, 2, COL_AMBER);
    draw_rect(dst, 0, FX3_OSD_H - 24, FX3_OSD_W, 24, COL_HDR_BG);
    draw_text(dst, 10, FX3_OSD_H - 16, g_con.status_bar, COL_AMBER, 1);

    __sync_synchronize();
    g_con.front = back;
}

static void *con_painter_thr(void *arg) {
    (void)arg;
    uint32_t ticks = 0;
    while (g_con.running) {
        if (++ticks >= 40u) {
            ticks = 0;
            uint64_t cp0 = 0, cp1 = 0;
            if (read_grm_phys(&cp0, &cp1) != 0 ||
                (cp0 != g_con.mapped_p0 && cp0 != g_con.mapped_p1)) {
                /* DMM moved (e.g. USB screen -> Movie mode): unmap safely, wait for 300ms settle, remap! */
                if (g_con.map0) { munmap(g_con.map0, g_con.len0); g_con.map0 = NULL; g_con.fb0 = NULL; }
                if (g_con.map1) { munmap(g_con.map1, g_con.len1); g_con.map1 = NULL; g_con.fb1 = NULL; }
                uint64_t prev = 0;
                int stable = 0;
                for (int t = 0; t < 100 && g_con.running; t++) {
                    if (read_grm_phys(&cp0, &cp1) == 0 && cp0 == prev && cp0 != 0) {
                        if (++stable >= 3) break;
                    } else { prev = cp0; stable = 0; }
                    usleep(100000u);
                }
                if (stable >= 3 && g_con.running && g_con.fd_mem >= 0) {
                    g_con.map0 = map_osd_phys(g_con.fd_mem, cp0, &g_con.fb0, &g_con.len0);
                    if (cp1 && cp1 != cp0) g_con.map1 = map_osd_phys(g_con.fd_mem, cp1, &g_con.fb1, &g_con.len1);
                    g_con.mapped_p0 = cp0; g_con.mapped_p1 = cp1;
                    if (g_con.fb0 && g_con.saved0) memcpy(g_con.saved0, g_con.fb0, FX3_OSD_BYTES);
                    if (g_con.fb1 && g_con.saved1) memcpy(g_con.saved1, g_con.fb1, FX3_OSD_BYTES);
                }
                continue;
            }
        }
        const uint16_t *src = g_con.stage[g_con.front];
        if (g_con.fb0) { memcpy(g_con.fb0, src, FX3_OSD_BYTES); dcache_clean_range(g_con.fb0, FX3_OSD_BYTES); }
        if (g_con.fb1) { memcpy(g_con.fb1, src, FX3_OSD_BYTES); dcache_clean_range(g_con.fb1, FX3_OSD_BYTES); }
        usleep(5000u);
    }
    return NULL;
}

static int find_im_and_maps(void) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    int pid = -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        int p = atoi(de->d_name);
        if (p <= 1) continue;
        char path[64], cmd[128];
        snprintf(path, sizeof(path), "/proc/%d/cmdline", p);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, cmd, sizeof(cmd) - 1);
        close(fd);
        if (n > 0) { cmd[n] = '\0'; if (strstr(cmd, "im.elf")) { pid = p; break; } }
    }
    closedir(d);
    if (pid < 0) return -2;
    g_con.im_pid = pid;

    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/maps", pid);
    FILE *fp = fopen(mp, "r");
    if (!fp) return -3;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long st = 0;
        if (sscanf(line, "%llx-", &st) != 1) continue;
        if (!g_con.libobj_base  && strstr(line, "libObj.so"))              g_con.libobj_base  = (uint64_t)st;
        if (!g_con.libmcmn_base && strstr(line, "libInfraMediaCommon.so")) g_con.libmcmn_base = (uint64_t)st;
        if (!g_con.libmcfg_base && strstr(line, "libInfraMediaConfig.so")) g_con.libmcfg_base = (uint64_t)st;
    }
    fclose(fp);

    snprintf(mp, sizeof(mp), "/proc/%d/mem", pid);
    g_con.fd_im_rw = open(mp, O_RDWR);
    return (g_con.fd_im_rw >= 0 && g_con.libobj_base && g_con.libmcmn_base) ? 0 : -4;
}

static void con_start_osd(void) {
    if (!g_con.libobj_base || g_con.fd_im_rw < 0) return;
    /* Wait up to 15s for USB-disconnect -> Movie UI DMM settle (3 identical reads 100ms apart) */
    uint64_t p0 = 0, p1 = 0, prev_p0 = 0;
    int stable = 0;
    for (int tries = 0; tries < 150; tries++) {
        if (read_grm_phys(&p0, &p1) == 0 && p0 == prev_p0 && p0 != 0) {
            if (++stable >= 3) break;
        } else { prev_p0 = p0; stable = 0; }
        usleep(100000u);
    }
    if (stable < 3) return;

    g_con.fd_mem = open("/dev/mem", O_RDWR);
    if (g_con.fd_mem < 0) return;
    g_con.map0 = map_osd_phys(g_con.fd_mem, p0, &g_con.fb0, &g_con.len0);
    if (p1 && p1 != p0) g_con.map1 = map_osd_phys(g_con.fd_mem, p1, &g_con.fb1, &g_con.len1);
    if (!g_con.fb0) return;

    g_con.mapped_p0 = p0; g_con.mapped_p1 = p1;
    g_con.saved0 = (uint16_t *)malloc(FX3_OSD_BYTES);
    if (g_con.saved0) memcpy(g_con.saved0, g_con.fb0, FX3_OSD_BYTES);
    if (g_con.fb1) {
        g_con.saved1 = (uint16_t *)malloc(FX3_OSD_BYTES);
        if (g_con.saved1) memcpy(g_con.saved1, g_con.fb1, FX3_OSD_BYTES);
    }
    pthread_mutex_lock(&g_con.mtx);
    con_redraw_locked();
    pthread_mutex_unlock(&g_con.mtx);
    g_con.running = 1;
    if (pthread_create(&g_con.thr, NULL, con_painter_thr, NULL) == 0) g_con.thr_ok = 1;
}

static void con_stop_osd(void) {
    g_con.running = 0;
    if (g_con.thr_ok) { pthread_join(g_con.thr, NULL); g_con.thr_ok = 0; }
    if (g_con.fb0 && g_con.saved0) { memcpy(g_con.fb0, g_con.saved0, FX3_OSD_BYTES); dcache_clean_range(g_con.fb0, FX3_OSD_BYTES); }
    if (g_con.fb1 && g_con.saved1) { memcpy(g_con.fb1, g_con.saved1, FX3_OSD_BYTES); dcache_clean_range(g_con.fb1, FX3_OSD_BYTES); }
    if (g_con.map0) { munmap(g_con.map0, g_con.len0); g_con.map0 = NULL; }
    if (g_con.map1) { munmap(g_con.map1, g_con.len1); g_con.map1 = NULL; }
    if (g_con.fd_mem >= 0) { close(g_con.fd_mem); g_con.fd_mem = -1; }
    free(g_con.saved0); g_con.saved0 = NULL;
    free(g_con.saved1); g_con.saved1 = NULL;
}

static void con_status(const char *fmt, ...) {
    va_list ap;
    pthread_mutex_lock(&g_con.mtx);
    va_start(ap, fmt);
    vsnprintf(g_con.status_bar, sizeof(g_con.status_bar), fmt, ap);
    va_end(ap);
    con_redraw_locked();
    pthread_mutex_unlock(&g_con.mtx);
}

static void log_line(uint16_t col, const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", buf);
    fflush(stderr);

    pthread_mutex_lock(&g_con.mtx);
    if (g_con.nlines >= CON_MAX_LINES) {
        memmove(g_con.lines[0], g_con.lines[1], (CON_MAX_LINES - 1) * CON_LINE_LEN);
        memmove(&g_con.colors[0], &g_con.colors[1], (CON_MAX_LINES - 1) * sizeof(uint16_t));
        g_con.nlines = CON_MAX_LINES - 1;
    }
    snprintf(g_con.lines[g_con.nlines], CON_LINE_LEN, "%s", buf);
    g_con.colors[g_con.nlines] = col;
    g_con.nlines++;
    con_redraw_locked();
    pthread_mutex_unlock(&g_con.mtx);
}

/* ======================== Verified FX3 Red Tally LED ======================== */
typedef int (*osal_valloc_fn)(uint32_t qid, void **out, uint32_t sz, uint32_t prio);
typedef int (*osal_set_src_fn)(void *msg, uint32_t src_qid);
typedef int (*osal_snd_msg_fn)(uint32_t qid, void *msg);
typedef int (*osal_free_msg_fn)(uint32_t qid, void *msg);

static struct {
    void *h_uipc;
    osal_valloc_fn valloc;
    osal_set_src_fn set_src;
    osal_snd_msg_fn snd;
    osal_free_msg_fn free_msg;
    int ok;
} g_tally;

static void tally_init(void) {
    g_tally.h_uipc = dlopen("/usr/lib/libosal_uipc.so", RTLD_NOW | RTLD_GLOBAL);
    if (!g_tally.h_uipc) return;
    g_tally.valloc   = (osal_valloc_fn)dlsym(g_tally.h_uipc, "osal_valloc_msg_wait");
    g_tally.set_src  = (osal_set_src_fn)dlsym(g_tally.h_uipc, "osal_set_msg_src");
    g_tally.snd      = (osal_snd_msg_fn)dlsym(g_tally.h_uipc, "osal_snd_msg");
    g_tally.free_msg = (osal_free_msg_fn)dlsym(g_tally.h_uipc, "osal_free_msg");
    g_tally.ok = (g_tally.valloc && g_tally.set_src && g_tally.snd && g_tally.free_msg);
}

static void tally_set(int on) {
    if (!g_tally.ok) return;
    static const uint32_t ids[4] = { 0x6a, 0x83, 0x67, 0xd2 };
    for (int i = 0; i < 4; i++) {
        void *msg = NULL;
        if (g_tally.valloc(FX3_OSAL_TALLY_LED, &msg, 36u, 1u) != 0 || !msg) continue;
        g_tally.set_src(msg, 0x807e0030u);
        uint32_t *m = (uint32_t *)msg;
        memset(m, 0, 36u);
        m[0] = 1u; m[1] = ids[i]; m[3] = on ? 1u : 0u;
        m[4] = 0xffffffffu; m[5] = 0xffffffffu;
        if (g_tally.snd(FX3_OSAL_TALLY_LED, msg) != 0) (void)g_tally.free_msg(FX3_OSAL_TALLY_LED, msg);
    }
}

static void tally_blink(int count, int ms) {
    for (int i = 0; i < count; i++) {
        tally_set(1); usleep((useconds_t)ms * 1000u);
        tally_set(0); usleep((useconds_t)ms * 1000u);
    }
}

/* ======================== Helpers ======================== */
static int write_sysfs_str(const char *path, const char *val) {
    int fd = open(path, O_RDWR);
    if (fd < 0) fd = open(path, O_WRONLY);
    if (fd < 0) return -errno;
    ssize_t w = write(fd, val, strlen(val));
    int e = (w > 0) ? 0 : -errno;
    close(fd);
    return e;
}

static int read_im_cstr(uint64_t addr, char *out, size_t cap) {
    out[0] = '\0';
    if (addr < 0x10000ULL) return -1;
    for (size_t i = 0; i < cap - 1; i++) {
        if (im_read(addr + i, &out[i], 1) != 0) { out[i] = '\0'; return (i > 0) ? 0 : -1; }
        if (out[i] == '\0') return 0;
    }
    out[cap - 1] = '\0';
    return 0;
}

/* Discover the EXACT live Slot 2 path from im.elf's InfraMediaConfig table:
 * Verified on live FX3 7.02 (IMG_2135.jpg):
 *   MCFG[0] ID=0x1000 DEVID=0xDF20 PATH=/nondev/rm3  (Slot 1 - UNTOUCHED!)
 *   MCFG[1] ID=0x1010 DEVID=0xDF10 PATH=/nondev/rm2  (Slot 2 - TARGET!) */
static void discover_slot2_path(char *out_path, size_t cap) {
    snprintf(out_path, cap, "/nondev/rm2"); /* Verified FX3 7.02 Slot 2 */

    if (!g_con.libmcfg_base) {
        log_line(COL_AMBER, "  MCFG NOT MAPPED -> USING DEFAULT %s", out_path);
        return;
    }
    uint64_t ins = 0, tbl = 0;
    if (im_read_u64(g_con.libmcfg_base + MCFG_SINGLETON_PTR_OFF, &ins) != 0 || ins < 0x10000ULL ||
        im_read_u64(ins + 0x18ULL, &tbl) != 0 || tbl < 0x10000ULL) {
        log_line(COL_AMBER, "  MCFG TABLE N/A -> USING DEFAULT %s", out_path);
        return;
    }

    for (int i = 0; i < 16; i++) {
        uint64_t ent = tbl + (uint64_t)i * 0x110ULL;
        uint32_t mid = 0xffffu;
        uint16_t devid = 0;
        char path[24];
        memset(path, 0, sizeof(path));
        if (im_read_u32(ent + 0x00ULL, &mid) != 0 || mid == 0xffffu) continue;
        (void)im_read_u16(ent + 0x06ULL, &devid);
        (void)im_read(ent + 0x08ULL, path, 20);
        path[20] = '\0';
        if (path[0] == '/') {
            log_line((mid == 0x1010u) ? COL_GREEN : COL_WHITE,
                     "  MCFG[%d] ID=0x%x DEVID=0x%04x PATH=%s", i, mid, devid, path);
            if (mid == 0x1010u) {
                snprintf(out_path, cap, "%s", path);
            }
        }
    }
    log_line(COL_GREEN, "  TARGET SLOT 2 PATH: %s (SLOT 1 UNTOUCHED)", out_path);
}

/* Patch ONLY Slot 2 (/nondev/rm2) in im.elf's live libInfraMediaCommon.so RAM:
 *   - Keeps root[/nondev/rm2] (mcmn_drv_rm_mount) intact so Slot 2 hotplug fires normally!
 *   - Redirects dev[/nondev/rm2].open -> mcmn_drv_scsi_open
 *   - Applies byte-verified 5-instruction RAM patch in mcmn_drv_scsi_open -> direct "/dev/sda" (V90) */
static int patch_slot2_to_scsi_in_ram(const char *slot2_path) {
    uint64_t base = g_con.libmcmn_base;
    uint64_t dev_arr = 0;
    uint32_t dev_cnt = 0;

    if (im_read_u64(base + MCMN_DEVINFO_PTR_OFF, &dev_arr) != 0 ||
        im_read_u32(base + MCMN_DEVINFO_CNT_OFF, &dev_cnt) != 0) {
        log_line(COL_RED, "  ERR: READ LIBINFRAMEDIACOMMON TABLES FAIL");
        return -1;
    }
    if (dev_arr < 0x10000ULL || dev_cnt > 128u) {
        log_line(COL_RED, "  ERR: INVALID TABLE BOUNDS");
        return -2;
    }

    uint64_t fn_scsi_open = base + MCMN_FN_SCSI_OPEN_OFF;

    /* 1. Patch devinfo entry for slot2_path ("/nondev/rm2") -> mcmn_drv_scsi_open */
    int dev_patched = 0;
    for (uint32_t i = 0; i < dev_cnt; i++) {
        uint64_t ent = dev_arr + (uint64_t)i * 0x20ULL;
        uint64_t name_ptr = 0;
        if (im_read_u64(ent + 0x00ULL, &name_ptr) != 0) continue;
        char name[32];
        if (read_im_cstr(name_ptr, name, sizeof(name)) != 0) continue;
        if (strcmp(name, slot2_path) == 0) {
            uint64_t old_fn = 0;
            (void)im_read_u64(ent + 0x18ULL, &old_fn);
            if (im_write_u64(ent + 0x18ULL, fn_scsi_open) == 0) {
                dev_patched++;
                log_line(COL_GREEN, "  DEV[%u] %s OPEN: 0x%llx -> SCSI_OPEN",
                         i, slot2_path, (unsigned long long)(old_fn - base));
            }
        }
    }
    if (dev_patched < 1) {
        log_line(COL_RED, "  ERR: %s NOT FOUND IN DEVINFO!", slot2_path);
        return -2;
    }

    /* 2. Byte-verified 5-instruction RAM patch inside mcmn_drv_scsi_open:
     *    always opens "/dev/sda" directly (zero /dev node races, dummy SD untouched!)
     *    + 1 MB DMA unit + SDXC (0x8202) + V90 (720 Mbps = 0x2d0) */
    static const struct { uint64_t off; uint32_t orig; uint32_t repl; const char *tag; } patches[5] = {
        { MCMN_PATCH_ADRP_OFF, MCMN_PATCH_ADRP_ORIG, MCMN_PATCH_ADRP_NEW, "ADRP-SDA" },
        { MCMN_PATCH_ADD_OFF,  MCMN_PATCH_ADD_ORIG,  MCMN_PATCH_ADD_NEW,  "ADD-SDA"  },
        { MCMN_PATCH_XFER_OFF, MCMN_PATCH_XFER_ORIG, MCMN_PATCH_XFER_NEW, "1MB-DMA"  },
        { MCMN_PATCH_SPD_OFF,  MCMN_PATCH_SPD_ORIG,  MCMN_PATCH_SPD_NEW,  "V90-720M" },
        { MCMN_PATCH_TYPE_OFF, MCMN_PATCH_TYPE_ORIG, MCMN_PATCH_TYPE_NEW, "SDXC8202" },
    };
    int code_ok = 0;
    for (int i = 0; i < 5; i++) {
        uint32_t cur = 0;
        if (im_read_u32(base + patches[i].off, &cur) != 0) {
            log_line(COL_RED, "  PATCH %s READ FAIL", patches[i].tag);
            return -3;
        }
        if (cur == patches[i].repl) { code_ok++; continue; }
        if (cur != patches[i].orig) {
            log_line(COL_RED, "  PATCH %s MISMATCH GOT=0x%08x", patches[i].tag, cur);
            return -4;
        }
        if (im_write_u32(base + patches[i].off, patches[i].repl) != 0) {
            log_line(COL_RED, "  PATCH %s WRITE FAIL ERRNO=%d", patches[i].tag, errno);
            return -5;
        }
        code_ok++;
    }
    log_line(COL_GREEN, "  SCSI_OPEN RAM PATCH: %d/5 (DIRECT /DEV/SDA + V90)", code_ok);
    return (dev_patched >= 1 && code_ok == 5) ? 0 : -6;
}

static void kill_prev_mount_daemons(void) {
    pid_t me = getpid();
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        pid_t p = (pid_t)atoi(de->d_name);
        if (p <= 1 || p == me) continue;
        char path[64], cmd[128];
        snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)p);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, cmd, sizeof(cmd) - 1);
        close(fd);
        if (n > 0) {
            cmd[n] = '\0';
            if (strstr(cmd, "fx3_usb_ssd_mount")) (void)kill(p, SIGKILL);
        }
    }
    closedir(d);
}

static void log_otgcore_holders(void) {
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char fddir[64];
        snprintf(fddir, sizeof(fddir), "/proc/%s/fd", de->d_name);
        DIR *fd_d = opendir(fddir);
        if (!fd_d) continue;
        struct dirent *fde;
        while ((fde = readdir(fd_d)) != NULL) {
            if (fde->d_name[0] == '.') continue;
            char lp[96], dst[128];
            snprintf(lp, sizeof(lp), "%s/%s", fddir, fde->d_name);
            ssize_t n = readlink(lp, dst, sizeof(dst) - 1);
            if (n > 0) {
                dst[n] = '\0';
                if (strstr(dst, "otgcore")) {
                    char cp[64], cmd[64]; cmd[0] = '\0';
                    snprintf(cp, sizeof(cp), "/proc/%s/cmdline", de->d_name);
                    int cfd = open(cp, O_RDONLY);
                    if (cfd >= 0) { ssize_t cn = read(cfd, cmd, sizeof(cmd) - 1); if (cn > 0) cmd[cn] = '\0'; close(cfd); }
                    log_line(COL_AMBER, "  OTGCORE HELD BY PID=%s (%s) FD=%s", de->d_name, cmd, fde->d_name);
                }
            }
        }
        closedir(fd_d);
    }
    closedir(d);
}

/* Find which FD inside im.elf points to /dev/usb/otgcore (returns -1 if none) */
static int find_im_otgcore_fd(pid_t im_pid) {
    char fddir[64];
    snprintf(fddir, sizeof(fddir), "/proc/%d/fd", (int)im_pid);
    DIR *fd_d = opendir(fddir);
    if (!fd_d) return -1;
    int found = -1;
    struct dirent *fde;
    while ((fde = readdir(fd_d)) != NULL) {
        if (fde->d_name[0] < '0' || fde->d_name[0] > '9') continue;
        char lp[96], dst[128];
        snprintf(lp, sizeof(lp), "%s/%s", fddir, fde->d_name);
        ssize_t n = readlink(lp, dst, sizeof(dst) - 1);
        if (n > 0) {
            dst[n] = '\0';
            if (strstr(dst, "otgcore")) {
                found = atoi(fde->d_name);
                break;
            }
        }
    }
    closedir(fd_d);
    return found;
}

/* Locate an existing `svc #0` (0xd4000001) instruction inside im.elf's libc .text
 * (zero bytes of im.elf code ever modified!) */
static uint64_t find_im_svc0_addr(pid_t im_pid) {
    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/maps", (int)im_pid);
    FILE *f = fopen(mp, "r");
    if (!f) return 0;
    char line[512];
    uint64_t svc_va = 0;
    uint32_t buf[1024];
    while (fgets(line, sizeof(line), f)) {
        if (!strstr(line, " r-xp ")) continue;
        if (!strstr(line, "libc-") && !strstr(line, "libc.so")) continue;
        unsigned long long s = 0, e = 0;
        if (sscanf(line, "%llx-%llx", &s, &e) != 2 || e <= s) continue;
        uint64_t scan_end = s + 256ULL * 1024ULL;
        if (scan_end > e) scan_end = e;
        for (uint64_t va = s; va + sizeof(buf) <= scan_end; va += sizeof(buf)) {
            if (im_read(va, buf, sizeof(buf)) != 0) break;
            for (size_t i = 0; i < sizeof(buf) / 4u; i++) {
                if (buf[i] == 0xd4000001u) { /* svc #0 */
                    svc_va = va + (uint64_t)i * 4ULL;
                    break;
                }
            }
            if (svc_va) break;
        }
        if (svc_va) break;
    }
    fclose(f);
    return svc_va;
}

/* Run one __NR_ioctl syscall inside a ptrace-stopped im.elf thread via PTRACE_SYSCALL */
static int ptrace_run_ioctl(pid_t tid, uint64_t svc_va, const struct fx3_aarch64_regs *base_regs,
                            int fd, unsigned long req, uint64_t arg, long *out_ret) {
    struct fx3_aarch64_regs r = *base_regs;
    r.pc = svc_va;
    r.regs[0] = (uint64_t)(int64_t)fd;
    r.regs[1] = (uint64_t)req;
    r.regs[2] = arg;
    r.regs[8] = (uint64_t)__NR_ioctl;
    struct iovec iov = { .iov_base = &r, .iov_len = sizeof(r) };
    if (ptrace(PTRACE_SETREGSET, tid, (void *)(uintptr_t)NT_PRSTATUS, &iov) != 0) return -1;

    /* Stop 1: syscall-enter; Stop 2: syscall-exit */
    for (int phase = 0; phase < 2; phase++) {
        int sig = 0;
        for (int guard = 0; guard < 16; guard++) {
            if (ptrace(PTRACE_SYSCALL, tid, NULL, (void *)(uintptr_t)sig) != 0) return -2;
            int st = 0;
            if (waitpid(tid, &st, __WALL) < 0) return -3;
            if (!WIFSTOPPED(st)) return -4;
            int ws = WSTOPSIG(st);
            if (ws == (SIGTRAP | 0x80)) break;
            sig = (ws == SIGSTOP || ws == SIGTRAP) ? 0 : ws;
        }
    }
    if (ptrace(PTRACE_GETREGSET, tid, (void *)(uintptr_t)NT_PRSTATUS, &iov) != 0) return -5;
    if (out_ret) *out_ret = (long)(int64_t)r.regs[0];
    return 0;
}

/* Execute STOP + SET_SPEED(6) + START_HOST using im.elf's own already-open /dev/usb/otgcore FD! */
static int remote_otgcore_start_host(pid_t im_pid, int im_fd, long *r0, long *r1, long *r2) {
    *r0 = *r1 = *r2 = -999;
    uint64_t svc_va = find_im_svc0_addr(im_pid);
    if (!svc_va) {
        log_line(COL_RED, "  PTRACE: NO SVC #0 IN IM.ELF LIBC");
        return -1;
    }

    /* Pick a clean thread in im.elf (prefer one NOT mid-ERESTARTSYS) */
    pid_t chosen = -1;
    struct fx3_aarch64_regs orig_regs;
    memset(&orig_regs, 0, sizeof(orig_regs));
    int was_erestart = 0;

    char taskdir[64];
    snprintf(taskdir, sizeof(taskdir), "/proc/%d/task", (int)im_pid);
    DIR *td = opendir(taskdir);
    pid_t cand[24];
    int ncand = 0;
    if (td) {
        struct dirent *de;
        while ((de = readdir(td)) != NULL && ncand < 24) {
            if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
            pid_t t = (pid_t)atoi(de->d_name);
            if (t > 1) cand[ncand++] = t;
        }
        closedir(td);
    }
    if (ncand == 0) cand[ncand++] = im_pid;

    for (int pass = 0; pass < 2 && chosen < 0; pass++) {
        for (int i = 0; i < ncand; i++) {
            pid_t t = cand[i];
            if (ptrace(PTRACE_ATTACH, t, NULL, NULL) != 0) continue;
            int st = 0;
            if (waitpid(t, &st, __WALL) < 0 || !WIFSTOPPED(st)) {
                ptrace(PTRACE_DETACH, t, NULL, NULL);
                continue;
            }
            struct fx3_aarch64_regs rr;
            struct iovec iov = { .iov_base = &rr, .iov_len = sizeof(rr) };
            if (ptrace(PTRACE_GETREGSET, t, (void *)(uintptr_t)NT_PRSTATUS, &iov) != 0) {
                ptrace(PTRACE_DETACH, t, NULL, NULL);
                continue;
            }
            int64_t x0 = (int64_t)rr.regs[0];
            int er = (x0 <= -512 && x0 >= -516);
            if (pass == 0 && er) {
                ptrace(PTRACE_DETACH, t, NULL, NULL);
                continue;
            }
            chosen = t;
            orig_regs = rr;
            was_erestart = er;
            break;
        }
    }
    if (chosen < 0) {
        log_line(COL_RED, "  PTRACE ATTACH IM.ELF FAIL ERRNO=%d", errno);
        return -2;
    }

    (void)ptrace(PTRACE_SETOPTIONS, chosen, NULL, (void *)(uintptr_t)PTRACE_O_TRACESYSGOOD);

    /* Save 16 bytes below redzone for uint8_t mode = 6 */
    uint64_t scratch = (orig_regs.sp - 128ULL) & ~15ULL;
    uint8_t saved[16], payload[16];
    memset(saved, 0, sizeof(saved));
    memset(payload, 0, sizeof(payload));
    payload[0] = 6u;
    int mem_ok = (im_read(scratch, saved, sizeof(saved)) == 0 &&
                  im_write(scratch, payload, sizeof(payload)) == 0);

    int rc = -3;
    if (mem_ok) {
        int e0 = ptrace_run_ioctl(chosen, svc_va, &orig_regs, im_fd, OTGCORE_IOCTL_STOP, 0ULL, r0);
        int e1 = (e0 == 0) ? ptrace_run_ioctl(chosen, svc_va, &orig_regs, im_fd, OTGCORE_IOCTL_SET_SPEED, scratch, r1) : -1;
        int e2 = (e1 == 0) ? ptrace_run_ioctl(chosen, svc_va, &orig_regs, im_fd, OTGCORE_IOCTL_START_HOST, 0ULL, r2) : -1;
        (void)im_write(scratch, saved, sizeof(saved));
        rc = (e0 == 0 && e1 == 0 && e2 == 0) ? 0 : -4;
    }

    /* Restore exact thread state cleanly (convert pending ERESTART* -> -EINTR if needed) */
    if (was_erestart) orig_regs.regs[0] = (uint64_t)(int64_t)-4;
    struct iovec iov = { .iov_base = &orig_regs, .iov_len = sizeof(orig_regs) };
    (void)ptrace(PTRACE_SETREGSET, chosen, (void *)(uintptr_t)NT_PRSTATUS, &iov);
    (void)ptrace(PTRACE_DETACH, chosen, NULL, NULL);

    log_line((rc == 0 && *r2 == 0) ? COL_GREEN : COL_RED,
             "  REMOTE IOCTL(TID=%d FD=%d): RC=%d STOP=%ld SPD6=%ld HOST=%ld",
             (int)chosen, im_fd, rc, *r0, *r1, *r2);
    return (rc == 0 && *r2 == 0) ? 0 : -5;
}

int main(void) {
    kill_prev_mount_daemons();
    memset(&g_con, 0, sizeof(g_con));
    g_con.fd_im_rw = -1; g_con.fd_mem = -1;
    pthread_mutex_init(&g_con.mtx, NULL);
    snprintf(g_con.status_bar, sizeof(g_con.status_bar), "ARMING USB-C 3.0 HOST FOR SLOT 2...");

    tally_init();
    tally_blink(2, 100);
    fprintf(stderr, "== FX3 7.02 Phase 2 v4: RAM-Only USB-C 3.0 SSD Slot-2 Recorder ==\n");
    fflush(stderr);

    /* Open green LCD immediately after CT6 finishes (~2s) — no blind 20s wait! */
    sleep(2);
    int im_rc = find_im_and_maps();
    con_start_osd();
    log_line((im_rc == 0) ? COL_GREEN : COL_RED,
             "[0] IM PID=%d RC=%d OBJ=0x%llx MCMN=0x%llx MCFG=0x%llx",
             g_con.im_pid, im_rc,
             (unsigned long long)g_con.libobj_base,
             (unsigned long long)g_con.libmcmn_base,
             (unsigned long long)g_con.libmcfg_base);
    if (im_rc != 0) {
        con_status("IM.ELF MAP ERROR (RC=%d) - SNAP PHOTO!", im_rc);
        sleep(15);
        con_stop_osd();
        tally_blink(5, 80);
        return 1;
    }

    /* Give user a clean 6-second visual countdown to unplug the Mac USB-C cable */
    log_line(COL_AMBER, "[1] UNPLUG MAC USB-C CABLE NOW (STARTING HOST IN 6S)...");
    for (int s = 6; s > 0; s--) {
        con_status("UNPLUG MAC USB-C CABLE NOW! HOST IN %02DS...", s);
        sleep(1);
    }

    /* Wake USB3 controller + enable 5V/900mA Source VBUS */
    int prc = write_sysfs_str(USB_PWR_CTRL_PATH, "on");
    int bp_fd = open("/dev/usb/buspwr", O_RDWR);
    int brc = (bp_fd >= 0) ? ioctl(bp_fd, BUSPWR_IOCTL_SET_ROLE, 2UL) : -1;
    usleep(300000u);

    /* Start SuperSpeed USB 3.0 Host: direct open() if free, else seamless remote ioctl on im.elf's FD! */
    int host_ok = 0;
    int otg_fd = open("/dev/usb/otgcore", O_RDWR);
    if (otg_fd >= 0) {
        int r0 = ioctl(otg_fd, OTGCORE_IOCTL_STOP);
        uint8_t mode = 6u;
        int r1 = ioctl(otg_fd, OTGCORE_IOCTL_SET_SPEED, &mode);
        int r2 = ioctl(otg_fd, OTGCORE_IOCTL_START_HOST);
        log_line((r2 == 0) ? COL_GREEN : COL_RED,
                 "  DIRECT PWR=%d SRC(2)=%d STOP=%d SPD6=%d HOST=%d E=%d", prc, brc, r0, r1, r2, errno);
        host_ok = (r2 == 0);
    } else {
        int im_otg_fd = find_im_otgcore_fd(g_con.im_pid);
        log_line(COL_AMBER, "  OTGCORE HELD BY IM.ELF FD=%d -> USING REMOTE IOCTL!", im_otg_fd);
        if (im_otg_fd >= 0) {
            long r0 = 0, r1 = 0, r2 = 0;
            log_line(COL_WHITE, "  PWR=%d SRC(2)=%d", prc, brc);
            host_ok = (remote_otgcore_start_host(g_con.im_pid, im_otg_fd, &r0, &r1, &r2) == 0);
        } else {
            log_otgcore_holders();
        }
    }
    if (!host_ok) {
        con_status("USB3 HOST FAILED - SNAP PHOTO!");
        sleep(15);
        con_stop_osd();
        return 2;
    }

    log_line(COL_AMBER, "[2] PLUG IN SPARE EXFAT USB-C SSD (30S)...");
    int sda_ok = 0;
    for (int s = 30; s > 0; s--) {
        tally_set((s & 1) ? 1 : 0);
        con_status("PLUG IN SPARE EXFAT USB-C SSD! (%02DS)", s);
        if (access("/dev/sda", R_OK | W_OK) == 0) {
            int tfd = open("/dev/sda", O_RDWR);
            if (tfd >= 0) {
                uint64_t sz = 0;
                (void)ioctl(tfd, BLKGETSIZE64, &sz);
                close(tfd);
                if (sz > 0) { sda_ok = 1; break; }
            }
        }
        sleep(1);
    }

    if (!sda_ok) {
        tally_set(0);
        log_line(COL_RED, "  NO WRITABLE /DEV/SDA DETECTED IN 30S!");
        con_status("NO SSD FOUND - RESTORING USB DEVICE MODE");
        sleep(6);
        if (otg_fd >= 0) { (void)ioctl(otg_fd, OTGCORE_IOCTL_STOP); close(otg_fd); }
        if (bp_fd >= 0)  { (void)ioctl(bp_fd, BUSPWR_IOCTL_SET_ROLE, 1UL); close(bp_fd); }
        (void)write_sysfs_str(USB_PWR_CTRL_PATH, "auto");
        con_stop_osd();
        tally_blink(3, 120);
        return 3;
    }

    tally_set(1);
    uint64_t ssd_bytes = 0;
    int sfd = open("/dev/sda", O_RDONLY);
    if (sfd >= 0) {
        (void)ioctl(sfd, BLKGETSIZE64, &ssd_bytes);
        uint8_t sec0[512];
        if (pread(sfd, sec0, 512, 0) == 512) {
            int is_exfat = (memcmp(sec0 + 3, "EXFAT   ", 8) == 0);
            log_line(COL_GREEN, "  SSD /DEV/SDA: %.2f GB  SIG=%02X%02X P0=%02X EXFAT=%d",
                     (double)ssd_bytes / (1024.0 * 1024.0 * 1024.0),
                     sec0[510], sec0[511], sec0[446 + 4], is_exfat);
        }
        close(sfd);
    }

    log_line(COL_CYAN, "[3] DISCOVERING LIVE FX3 MEDIA SLOTS...");
    char slot2_path[24];
    discover_slot2_path(slot2_path, sizeof(slot2_path));

    log_line(COL_CYAN, "[4] REDIRECTING %s -> DIRECT /DEV/SDA (V90)", slot2_path);
    int pr = patch_slot2_to_scsi_in_ram(slot2_path);
    if (pr != 0) {
        tally_set(0);
        log_line(COL_RED, "  REDIRECT FAILED (PR=%d)!", pr);
        con_status("SLOT 2 REDIRECT FAILED - SNAP A PHOTO");
        sleep(15);
        con_stop_osd();
        return 4;
    }

    log_line(COL_GREEN, "================================================");
    log_line(COL_GREEN, "SLOT 2 (%s) IS NOW YOUR USB-C SSD!", slot2_path);
    log_line(COL_AMBER, "1) WAIT FOR SCREEN TO CLOSE (10S)");
    log_line(COL_AMBER, "2) POP ANY DUMMY SD INTO SLOT 2");
    log_line(COL_AMBER, "3) SET RECORD MEDIA = SLOT 2 & HIT REC!");
    log_line(COL_WHITE, "(DUMMY SD NEVER WRITTEN! POWER OFF TO REVERT)");
    log_line(COL_GREEN, "================================================");

    for (int s = 10; s > 0; s--) {
        con_status("READY! RETURNING TO CAMERA UI IN %02DS...", s);
        sleep(1);
    }

    con_stop_osd();
    tally_set(0);
    tally_blink(3, 100);
    fprintf(stderr, "OUTCOME: USB_SSD_SLOT2_ARMED (%s -> /dev/sda)\n", slot2_path);
    fflush(stderr);

    /* Keep otg_fd & bp_fd open while camera is powered on */
    for (;;) sleep(60);
    return 0;
}
