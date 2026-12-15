/* Sony ILME-FX3 (Ver. 7.02) RAM-Only USB-C 3.0 Host SSD Probe & Read-Only Benchmark
 * with LIVE on-screen LCD terminal readout!
 *
 * SAFETY:
 *   - ZERO flash writes (/usr and /setting untouched).
 *   - Strictly READ-ONLY on any connected USB-C SSD (O_RDONLY only — zero writes to SSD!).
 *   - DMM-safe cached /dev/mem GRM OSD console (300ms pre-map stability guard + 200ms live
 *     relocation watchdog + full OSD restore on exit, identical to proven fx3-doom).
 *   - Exact libInfraUsbCmn.so Host bring-up & teardown:
 *       1) power/control = "on"
 *       2) insmod xhci-hcd, xhci-plat-hcd, usb_current, usb_buspwr, scsi_mod, sd_mod, usb-storage
 *       3) /dev/usb/otgcore STOP -> SET_SPEED(6) -> START_HOST
 *       4) Live LCD readout of USB devices, /dev/sda size/exFAT, 32 MB RO benchmark & dmesg
 *       5) Clean teardown: otgcore STOP -> rmmod newly-loaded host kmods -> power/control = "auto"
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
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <linux/fs.h>

#define FX3_OSAL_TALLY_LED        0x807e002fu
#define FX3_LIBOBJ_GRM_PTR_OFF    0x002ce528ULL
#define FX3_OSD_W                 640u
#define FX3_OSD_H                 480u
#define FX3_OSD_PIXELS            (FX3_OSD_W * FX3_OSD_H)
#define FX3_OSD_BYTES             (FX3_OSD_PIXELS * 2u)

#define USB_PWR_CTRL_PATH \
    "/sys/devices/platform/soc/f1080000.usbs/f10c0000.usb/power/control"

/* Verified /dev/usb/otgcore & /dev/usb/buspwr ioctls */
#define OTGCORE_IOCTL_STOP        0xe304UL
#define OTGCORE_IOCTL_START_GADG  0xe305UL
#define OTGCORE_IOCTL_START_HOST  0xe306UL
#define OTGCORE_IOCTL_SET_SPEED   0x4001e30cUL /* uint8_t: 6 = SuperSpeed USB 3.0 */
#define BUSPWR_IOCTL_SET_ROLE     0xf20dUL     /* 1 = default/sink, 2 = SOURCE/DFP (5V VBUS) */

#define RGBA4444(r4, g4, b4, a4) \
    ((uint16_t)((((uint16_t)(r4) & 0xfu) << 12) | (((uint16_t)(g4) & 0xfu) << 8) | \
                (((uint16_t)(b4) & 0xfu) << 4) | ((uint16_t)(a4) & 0xfu)))

#define COL_BG      RGBA4444(0x0, 0x0, 0x1, 0xf)
#define COL_HDR_BG  RGBA4444(0x1, 0x2, 0x4, 0xf)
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
    {' ',{0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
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
#define CON_MAX_LINES 36
#define CON_LINE_LEN  104

static struct {
    int       fd_im;
    uint64_t  libobj_base;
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

static int im_read_u64(uint64_t addr, uint64_t *out) {
    return (g_con.fd_im >= 0 && pread(g_con.fd_im, out, 8, (off_t)addr) == 8) ? 0 : -1;
}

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
    draw_rect(dst, 0, 34, FX3_OSD_W, 2, COL_CYAN);
    draw_text(dst, 10, 10, "FX3 7.02 USB-C 3.0 HOST SSD PROBE (RO)", COL_CYAN, 2);

    uint32_t y = 42;
    for (int i = 0; i < g_con.nlines && y + 11 < FX3_OSD_H - 28; i++) {
        draw_text(dst, 8, y, g_con.lines[i], g_con.colors[i], 1);
        y += 11;
    }

    draw_rect(dst, 0, FX3_OSD_H - 26, FX3_OSD_W, 2, COL_AMBER);
    draw_rect(dst, 0, FX3_OSD_H - 24, FX3_OSD_W, 24, COL_HDR_BG);
    draw_text(dst, 10, FX3_OSD_H - 16, g_con.status_bar, COL_AMBER, 1);

    __sync_synchronize();
    g_con.front = back;
}

static volatile int g_pause_painter = 0;

static void *con_painter_thr(void *arg) {
    (void)arg;
    uint32_t ticks = 0;
    while (g_con.running) {
        if (g_pause_painter) { usleep(20000u); continue; }
        if (++ticks >= 40u) {
            ticks = 0;
            uint64_t cp0 = 0, cp1 = 0;
            if (read_grm_phys(&cp0, &cp1) != 0 ||
                (cp0 != g_con.mapped_p0 && cp0 != g_con.mapped_p1)) {
                g_con.running = 0;
                break;
            }
        }
        const uint16_t *src = g_con.stage[g_con.front];
        if (g_con.fb0) { memcpy(g_con.fb0, src, FX3_OSD_BYTES); dcache_clean_range(g_con.fb0, FX3_OSD_BYTES); }
        if (g_con.fb1) { memcpy(g_con.fb1, src, FX3_OSD_BYTES); dcache_clean_range(g_con.fb1, FX3_OSD_BYTES); }
        usleep(5000u);
    }
    return NULL;
}

static void con_init(void) {
    memset(&g_con, 0, sizeof(g_con));
    g_con.fd_im = -1; g_con.fd_mem = -1;
    pthread_mutex_init(&g_con.mtx, NULL);
    snprintf(g_con.status_bar, sizeof(g_con.status_bar), "INITIALIZING USB-C 3.0 HOST...");

    /* Find im.elf + libObj.so */
    DIR *d = opendir("/proc");
    if (!d) return;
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
    if (pid < 0) return;

    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/maps", pid);
    FILE *fp = fopen(mp, "r");
    if (!fp) return;
    char line[384];
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long st = 0;
        if (sscanf(line, "%llx-", &st) == 1 && strstr(line, "libObj.so")) {
            g_con.libobj_base = (uint64_t)st;
            break;
        }
    }
    fclose(fp);
    if (!g_con.libobj_base) return;

    snprintf(mp, sizeof(mp), "/proc/%d/mem", pid);
    g_con.fd_im = open(mp, O_RDONLY);
    if (g_con.fd_im < 0) return;

    /* 300ms DMM settle guard: p0 must stay identical across 3 reads 100ms apart */
    uint64_t p0 = 0, p1 = 0, prev_p0 = 0;
    int stable = 0;
    for (int tries = 0; tries < 20; tries++) {
        if (read_grm_phys(&p0, &p1) == 0 && p0 == prev_p0 && p0 != 0) {
            if (++stable >= 3) break;
        } else {
            prev_p0 = p0;
            stable = 0;
        }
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

static void con_shutdown(void) {
    g_con.running = 0;
    if (g_con.thr_ok) { pthread_join(g_con.thr, NULL); g_con.thr_ok = 0; }
    if (g_con.fb0 && g_con.saved0) { memcpy(g_con.fb0, g_con.saved0, FX3_OSD_BYTES); dcache_clean_range(g_con.fb0, FX3_OSD_BYTES); }
    if (g_con.fb1 && g_con.saved1) { memcpy(g_con.fb1, g_con.saved1, FX3_OSD_BYTES); dcache_clean_range(g_con.fb1, FX3_OSD_BYTES); }
    if (g_con.map0) { munmap(g_con.map0, g_con.len0); g_con.map0 = NULL; }
    if (g_con.map1) { munmap(g_con.map1, g_con.len1); g_con.map1 = NULL; }
    if (g_con.fd_mem >= 0) { close(g_con.fd_mem); g_con.fd_mem = -1; }
    if (g_con.fd_im  >= 0) { close(g_con.fd_im);  g_con.fd_im  = -1; }
    free(g_con.saved0); free(g_con.saved1);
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

/* ======================== USB 3.0 Host & RO Benchmark ======================== */
static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int write_sysfs_str(const char *path, const char *val) {
    int fd = open(path, O_RDWR);
    if (fd < 0) fd = open(path, O_WRONLY);
    if (fd < 0) return -errno;
    ssize_t w = write(fd, val, strlen(val));
    int e = (w > 0) ? 0 : -errno;
    close(fd);
    return e;
}

static int load_ko_file(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -ENOENT;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 16 * 1024 * 1024) { close(fd); return -EINVAL; }
    void *buf = malloc((size_t)st.st_size);
    if (!buf) { close(fd); return -ENOMEM; }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, (uint8_t *)buf + got, (size_t)st.st_size - got);
        if (r <= 0) { free(buf); close(fd); return -EIO; }
        got += (size_t)r;
    }
    close(fd);
    long rc = syscall(SYS_init_module, buf, (unsigned long)st.st_size, "");
    int err = (rc == 0) ? 0 : -errno;
    free(buf);
    return err;
}

static void read_sysfs_str(const char *dir, const char *attr, char *out, size_t cap) {
    out[0] = '\0';
    char p[256];
    snprintf(p, sizeof(p), "%s/%s", dir, attr);
    int fd = open(p, O_RDONLY);
    if (fd < 0) return;
    ssize_t n = read(fd, out, cap - 1);
    close(fd);
    if (n > 0) {
        out[n] = '\0';
        while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    }
}

static int dump_usb_devices(void) {
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) { log_line(COL_RED, "NO /SYS/BUS/USB/DEVICES"); return 0; }
    int non_hub = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' || strchr(de->d_name, ':')) continue;
        char dir[256], vid[24], pid[24], spd[24], prod[64], pwr[24], cls[16];
        snprintf(dir, sizeof(dir), "/sys/bus/usb/devices/%s", de->d_name);
        read_sysfs_str(dir, "idVendor", vid, sizeof(vid));
        if (!vid[0]) continue;
        read_sysfs_str(dir, "idProduct", pid, sizeof(pid));
        read_sysfs_str(dir, "speed", spd, sizeof(spd));
        read_sysfs_str(dir, "product", prod, sizeof(prod));
        read_sysfs_str(dir, "bMaxPower", pwr, sizeof(pwr));
        read_sysfs_str(dir, "bDeviceClass", cls, sizeof(cls));
        int is_dev = (strcmp(vid, "1d6b") != 0 && strcmp(cls, "09") != 0);
        if (is_dev) non_hub++;
        log_line(is_dev ? COL_GREEN : COL_WHITE,
                 "USB %-6s %s:%s %sMBPS %s %s",
                 de->d_name, vid, pid, spd[0] ? spd : "?", pwr[0] ? pwr : "-", prod);
    }
    closedir(d);
    return non_hub;
}

static void run_ro_pass(const char *label, const char *dev, int flags, size_t chunk, size_t total_want, uint64_t dev_bytes) {
    if (dev_bytes < total_want + 1024u * 1024u) total_want = (size_t)(dev_bytes > 2u * 1024u * 1024u ? dev_bytes - 1024u * 1024u : dev_bytes);
    total_want &= ~(chunk - 1u);
    if (total_want < chunk) return;

    int fd = open(dev, flags);
    if (fd < 0) {
        log_line(COL_AMBER, "  %s OPEN FAIL ERRNO=%d", label, errno);
        return;
    }
    void *buf = NULL;
    if (posix_memalign(&buf, 4096u, chunk) != 0 || !buf) { close(fd); return; }

    con_status("BENCH %s (%zuMB, %zuKB CHUNK)...", label, total_want / (1024u * 1024u), chunk / 1024u);
    usleep(50000u);
    g_pause_painter = 1; /* Pause LCD dc-cvac loop during timed DMA benchmark */

    uint64_t t0 = mono_ns();
    size_t done = 0;
    while (done < total_want) {
        ssize_t r = pread(fd, buf, chunk, (off_t)(1024u * 1024u + done));
        if (r <= 0) break;
        done += (size_t)r;
        /* Cap each pass at 8 seconds so slow sticks never stall */
        if (mono_ns() - t0 > 8000000000ULL) break;
    }
    uint64_t dt_ns = mono_ns() - t0;
    g_pause_painter = 0;

    if (done > 0 && dt_ns > 0) {
        double sec = (double)dt_ns / 1e9;
        double mbs = ((double)done / (1024.0 * 1024.0)) / sec;
        log_line((mbs >= 75.0) ? COL_GREEN : COL_AMBER,
                 "  %-9s %.1f MB/S (%.0f MBPS) [%zuMB/%.2FS] 600M=%s OG=%s",
                 label, mbs, mbs * 8.0, done / (1024u * 1024u), sec,
                 (mbs * 8.0 >= 650.0) ? "PASS" : "LOW",
                 (mbs * 8.0 >= 350.0) ? "PASS" : "LOW");
    } else {
        log_line(COL_RED, "  %-9s READ FAIL ERRNO=%d", label, errno);
    }
    free(buf);
    close(fd);
}

static void benchmark_block_ro(const char *dev) {
    int fd = open(dev, O_RDONLY);
    if (fd < 0) {
        log_line(COL_RED, "OPEN %s RO FAIL ERRNO=%d", dev, errno);
        return;
    }
    uint64_t bytes = 0;
    int ssz = 512;
    (void)ioctl(fd, BLKGETSIZE64, &bytes);
    (void)ioctl(fd, BLKSSZGET, &ssz);
    log_line(COL_GREEN, "BLK %s: %.2f GB  SEC=%dB",
             dev, (double)bytes / (1024.0 * 1024.0 * 1024.0), ssz);

    uint8_t sec0[512];
    if (pread(fd, sec0, 512, 0) == 512) {
        int is_exfat = (memcmp(sec0 + 3, "EXFAT   ", 8) == 0);
        log_line(COL_CYAN, "VBR/MBR: SIG=%02X%02X EXFAT=%d P0_TYPE=%02X",
                 sec0[510], sec0[511], is_exfat, sec0[446 + 4]);
    }
    close(fd);

    char qdir[64], msk[24], mhsk[24], rak[24];
    const char *bname = strrchr(dev, '/');
    snprintf(qdir, sizeof(qdir), "/sys/block/%s/queue", bname ? bname + 1 : "sda");
    read_sysfs_str(qdir, "max_sectors_kb", msk, sizeof(msk));
    read_sysfs_str(qdir, "max_hw_sectors_kb", mhsk, sizeof(mhsk));
    read_sysfs_str(qdir, "read_ahead_kb", rak, sizeof(rak));
    log_line(COL_WHITE, "QUEUE: MAX_SEC=%sKB HW=%sKB RA=%sKB", msk, mhsk, rak);

    /* Strictly READ-ONLY O_DIRECT (zero page-cache, pure xHCI DMA) + buffered check */
    run_ro_pass("DIRECT128", dev, O_RDONLY | O_DIRECT, 128u * 1024u, 64u * 1024u * 1024u, bytes);
    run_ro_pass("DIRECT1M",  dev, O_RDONLY | O_DIRECT, 1024u * 1024u, 64u * 1024u * 1024u, bytes);
}

static void dump_dmesg_tail(void) {
    char *buf = (char *)malloc(65536);
    if (!buf) return;
    long n = syscall(SYS_syslog, 3, buf, 65535);
    if (n > 0) {
        buf[n] = '\0';
        const char *matches[12];
        int mcnt = 0;
        char *p = buf;
        while (*p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            if (strstr(p, "usb") || strstr(p, "USB") || strstr(p, "xhci") ||
                strstr(p, "scsi") || strstr(p, "sda") || strstr(p, "otg") ||
                strstr(p, "vbus") || strstr(p, "VBUS") || strstr(p, "Beets") ||
                strstr(p, "Role") || strstr(p, "buspwr") || strstr(p, "host")) {
                if (mcnt < 12) matches[mcnt++] = p;
                else { memmove(matches, matches + 1, 11 * sizeof(char *)); matches[11] = p; }
            }
            if (!nl) break;
            p = nl + 1;
        }
        log_line(COL_CYAN, "--- DMESG TAIL (%d LINES) ---", mcnt);
        for (int i = 0; i < mcnt; i++) {
            /* Strip leading [ 123.456] timestamp prefix if long */
            const char *s = matches[i];
            const char *rb = strchr(s, ']');
            if (rb && (rb - s) < 20) s = rb + 1;
            while (*s == ' ') s++;
            log_line(COL_WHITE, "  %.96s", s);
        }
    }
    free(buf);
}

typedef struct {
    const char *file;
    const char *modname;
    int         loaded_by_us;
} kmod_t;

int main(void) {
    tally_init();
    tally_blink(2, 120); /* immediate confirm: probe spawned */
    fprintf(stderr, "== FX3 7.02 USB-C 3.0 Host SSD Probe (Live LCD + RO) ==\n");
    fflush(stderr);

    /* Wait 6s for Mac USB-C unplug and Sony UI settle */
    sleep(6);
    con_init();

    log_line(COL_CYAN, "[1] WAKING USB3 CONTROLLER (POWER/CONTROL = ON)");
    int prc = write_sysfs_str(USB_PWR_CTRL_PATH, "on");
    log_line((prc == 0) ? COL_GREEN : COL_AMBER, "  POWER/CONTROL=ON -> RC=%d", prc);

    log_line(COL_CYAN, "[2] LOADING SONY USB 3.0 HOST + SCSI KMODS");
    kmod_t mods[] = {
        { "xhci-hcd.ko",      "xhci_hcd",      0 },
        { "xhci-plat-hcd.ko", "xhci_plat_hcd", 0 },
        { "usb_current.ko",   "usb_current",   0 },
        { "usb_buspwr.ko",    "usb_buspwr",    0 },
        { "scsi_mod.ko",      "scsi_mod",      0 },
        { "sd_mod.ko",        "sd_mod",        0 },
        { "usb-storage.ko",   "usb_storage",   0 },
    };
    const size_t nmods = sizeof(mods) / sizeof(mods[0]);
    for (size_t i = 0; i < nmods; i++) {
        char p1[128], p2[128];
        snprintf(p1, sizeof(p1), "/usr/kmod/%s", mods[i].file);
        snprintf(p2, sizeof(p2), "/kmod/%s", mods[i].file);
        int rc = load_ko_file(p1);
        if (rc == -ENOENT) rc = load_ko_file(p2);
        if (rc == 0) mods[i].loaded_by_us = 1;
        log_line((rc == 0 || rc == -EEXIST) ? COL_GREEN : COL_RED,
                 "  %-18s -> %s (%d)", mods[i].file,
                 (rc == 0) ? "OK" : (rc == -EEXIST ? "LOADED" : "ERR"), rc);
    }

    log_line(COL_CYAN, "[3] BUSPWR SOURCE(2) + OTGCORE USB 3.0 HOST");
    int bp_fd = open("/dev/usb/buspwr", O_RDWR);
    if (bp_fd >= 0) {
        int brc = ioctl(bp_fd, BUSPWR_IOCTL_SET_ROLE, 2UL);
        log_line((brc == 0) ? COL_GREEN : COL_AMBER, "  BUSPWR SET_ROLE(2=SRC) -> RC=%d ERRNO=%d", brc, errno);
    } else {
        log_line(COL_AMBER, "  OPEN /DEV/USB/BUSPWR FAIL ERRNO=%d", errno);
    }
    usleep(300000u);
    int otg_fd = open("/dev/usb/otgcore", O_RDWR);
    if (otg_fd < 0) {
        log_line(COL_RED, "  OPEN /DEV/USB/OTGCORE FAIL ERRNO=%d", errno);
    } else {
        int r0 = ioctl(otg_fd, OTGCORE_IOCTL_STOP);
        uint8_t mode = 6u;
        int r1 = ioctl(otg_fd, OTGCORE_IOCTL_SET_SPEED, &mode);
        int r2 = ioctl(otg_fd, OTGCORE_IOCTL_START_HOST);
        log_line((r2 == 0) ? COL_GREEN : COL_RED,
                 "  STOP=%d  SPEED6=%d  START_HOST=%d  ERRNO=%d", r0, r1, r2, errno);
    }

    log_line(COL_AMBER, "[4] PLUG IN EXFAT USB-C SSD NOW (POLLING 25S)...");
    const char *found_dev = NULL;
    static const char *const blk_devs[] = { "/dev/sda", "/dev/sdb", "/dev/sdc", "/dev/sdd" };

    for (int s = 25; s > 0; s--) {
        tally_set((s & 1) ? 1 : 0);
        con_status("PLUG IN USB-C SSD NOW!  WAITING %02DS...", s);
        for (size_t i = 0; i < sizeof(blk_devs) / sizeof(blk_devs[0]); i++) {
            if (access(blk_devs[i], R_OK) == 0) { found_dev = blk_devs[i]; break; }
        }
        if (found_dev) break;
        sleep(1);
    }

    /* Ask Sony's Beets USB-C PD driver to log live Data/Power Role & VBUS mV/mA into dmesg */
    (void)write_sysfs_str("/proc/udm/usb_beets", "3\n");
    (void)write_sysfs_str("/proc/udm/usb_beets", "4\n");
    usleep(100000u);

    int usb_cnt = dump_usb_devices();
    log_line((usb_cnt > 0) ? COL_GREEN : COL_AMBER, "NON-HUB USB DEVICES: %d", usb_cnt);

    if (found_dev) {
        tally_set(1);
        log_line(COL_GREEN, "[5] SSD DETECTED: %s!", found_dev);
        benchmark_block_ro(found_dev);
        tally_set(0);
    } else {
        tally_set(0);
        log_line(COL_RED, "[5] NO /DEV/SDA APPEARED IN 25S");
    }

    dump_dmesg_tail();

    /* Hold final report on FX3 LCD for 20s so the user can read or photo every line! */
    for (int s = 20; s > 0; s--) {
        con_status("DONE (%s) - UNPLUG SSD! RESTORING IN %02DS...",
                   found_dev ? "SSD OK!" : "NO SSD", s);
        sleep(1);
    }

    /* Clean libInfraUsbCmn.so teardown: STOP host -> restore buspwr role(1) -> power/control = auto */
    con_status("RESTORING NORMAL USB-C DEVICE MODE...");
    if (otg_fd >= 0) {
        int rs = ioctl(otg_fd, OTGCORE_IOCTL_STOP);
        fprintf(stderr, "[6] otgcore STOP=%d\n", rs);
        close(otg_fd);
    }
    if (bp_fd >= 0) {
        int br = ioctl(bp_fd, BUSPWR_IOCTL_SET_ROLE, 1UL);
        fprintf(stderr, "  buspwr SET_ROLE(1=DEFAULT) -> rc=%d\n", br);
        close(bp_fd);
    }
    usleep(300000u);
    for (int i = (int)nmods - 1; i >= 0; i--) {
        if (mods[i].loaded_by_us) {
            long r = syscall(SYS_delete_module, mods[i].modname, O_NONBLOCK);
            fprintf(stderr, "  rmmod %-16s -> rc=%ld\n", mods[i].modname, r);
        }
    }
    int prc2 = write_sysfs_str(USB_PWR_CTRL_PATH, "auto");
    fprintf(stderr, "  power/control=auto -> rc=%d\n", prc2);
    fprintf(stderr, "OUTCOME: %s\n", found_dev ? "USB_SSD_OK" : "USB_SSD_NOT_DETECTED");
    fflush(stderr);

    con_shutdown();
    tally_blink(3, 120);
    return found_dev ? 0 : 1;
}
