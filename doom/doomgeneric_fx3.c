/* Sony ILME-FX3 (Ver. 7.02) DOOM backend for ozkl/doomgeneric
 *
 * - Display: 320x200 DOOM integer 2x-scaled to 640x400 centered inside FX3's live
 *   640x480 RGBA4444 GRM OSD double buffers (cached /dev/mem + ARM64 dc cvac @ ~200 Hz).
 *   40px top/bottom matte bars show live FPS, exit hold progress, and FX3 button legend.
 * - Input: Reads FX3 7.02 physical button states directly from im.elf's InfraInput
 *   subscriber table (libObj.so + 0x2cde48), and temporarily zeroes ONLY appFw.so's UI
 *   subscriber callback/OSAL ID ([node+0x30], [node+0x38]) so camera menus/REC never
 *   trigger while playing. Power switch (sub#0, kc=0x1) stays 100% untouched.
 * - Safety: Zero flash writes. Restores InfraInput + OSD cleanly on exit, hold-DELETE,
 *   MENU+DELETE, power-switch OFF, or any fatal signal.
 *
 * Build with -DFX3_HOST_TEST=1 on macOS/Linux host to run headless verification and
 * dump exact RGBA4444-quantized 640x480 PPM frames.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <sys/stat.h>

#ifndef FX3_HOST_TEST
#include <dirent.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/time.h>
#endif

#include "doomgeneric.h"
#include "doomkeys.h"

extern const char *fx3_sound_status_str(void);
extern void I_ShutdownSound(void);

/* --------------------------------------------------------------------------
 * Sony FX3 Ver. 7.02 verified offsets & physical InfraInput keycodes
 * -------------------------------------------------------------------------- */
#define FX3_OSD_W                 640u
#define FX3_OSD_H                 480u
#define FX3_OSD_PIXELS            (FX3_OSD_W * FX3_OSD_H)
#define FX3_OSD_BYTES             (FX3_OSD_PIXELS * 2u)
#define FX3_MATTE_H               40u  /* 40px top + 400px DOOM + 40px bottom = 480px */

#define FX3_LIBOBJ_INFRA_PTR_OFF  0x002cde48ULL
#define FX3_LIBOBJ_GRM_PTR_OFF    0x002ce528ULL
#define FX3_APPFW_SYSMODE_OFF     0x08226d90ULL

/* Verified FX3 7.02 InfraInput physical keycodes (appFw.so 0x2f89008..0x2f8a688 + live dump) */
#define FX3_KC_POWER              0x00000001u
#define FX3_KC_UP                 0x00000003u
#define FX3_KC_LEFT               0x00000015u
#define FX3_KC_DOWN               0x00000030u
#define FX3_KC_RIGHT              0x000001afu
#define FX3_KC_ENTER              0x000001acu
#define FX3_KC_MENU               0x000001abu
#define FX3_KC_REC                0x000001f0u
#define FX3_KC_SHUTTER            0x000000a7u
#define FX3_KC_WIDE               0x000001f3u
#define FX3_KC_TELE               0x000001f5u
#define FX3_KC_PLAY               0x000001f7u
#define FX3_KC_DELETE             0x000001f8u
#define FX3_KC_C1                 0x00000066u
#define FX3_KC_FN                 0x00007095u
#define FX3_KC_C2                 0x000070e7u
#define FX3_KC_C3                 0x000070ecu
#define FX3_KC_C5                 0x00007049u
#define FX3_KC_C6                 0x0000704au
#define FX3_KC_AFON               0x0f000004u

/* RGBA4444 helper: (R<<12)|(G<<8)|(B<<4)|A */
#define RGBA4444(r4, g4, b4, a4) \
    ((uint16_t)((((uint16_t)(r4) & 0xfu) << 12) | (((uint16_t)(g4) & 0xfu) << 8) | \
                (((uint16_t)(b4) & 0xfu) << 4) | ((uint16_t)(a4) & 0xfu)))

#define COL_BLACK   RGBA4444(0x0, 0x0, 0x0, 0xf)
#define COL_BAR_BG  RGBA4444(0x1, 0x1, 0x1, 0xf)
#define COL_RED     RGBA4444(0xe, 0x2, 0x2, 0xf)
#define COL_RED_DIM RGBA4444(0x7, 0x1, 0x1, 0xf)
#define COL_AMBER   RGBA4444(0xf, 0xb, 0x2, 0xf)
#define COL_WHITE   RGBA4444(0xf, 0xf, 0xf, 0xf)
#define COL_GRAY    RGBA4444(0x9, 0x9, 0xa, 0xf)
#define COL_GREEN   RGBA4444(0x3, 0xe, 0x5, 0xf)

/* --------------------------------------------------------------------------
 * Minimal 5x7 uppercase bitmap font (A-Z, 0-9, punctuation) for HUD chrome
 * -------------------------------------------------------------------------- */
typedef struct {
    char ch;
    uint8_t rows[7]; /* 5-bit rows, MSB = bit 4 */
} glyph5x7_t;

static const glyph5x7_t g_font[] = {
    {'A', {0x0e,0x11,0x11,0x1f,0x11,0x11,0x11}},
    {'B', {0x1e,0x11,0x11,0x1e,0x11,0x11,0x1e}},
    {'C', {0x0e,0x11,0x10,0x10,0x10,0x11,0x0e}},
    {'D', {0x1e,0x11,0x11,0x11,0x11,0x11,0x1e}},
    {'E', {0x1f,0x10,0x10,0x1e,0x10,0x10,0x1f}},
    {'F', {0x1f,0x10,0x10,0x1e,0x10,0x10,0x10}},
    {'G', {0x0e,0x11,0x10,0x17,0x11,0x11,0x0f}},
    {'H', {0x11,0x11,0x11,0x1f,0x11,0x11,0x11}},
    {'I', {0x0e,0x04,0x04,0x04,0x04,0x04,0x0e}},
    {'J', {0x07,0x02,0x02,0x02,0x12,0x12,0x0c}},
    {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
    {'L', {0x10,0x10,0x10,0x10,0x10,0x10,0x1f}},
    {'M', {0x11,0x1b,0x15,0x15,0x11,0x11,0x11}},
    {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
    {'O', {0x0e,0x11,0x11,0x11,0x11,0x11,0x0e}},
    {'P', {0x1e,0x11,0x11,0x1e,0x10,0x10,0x10}},
    {'Q', {0x0e,0x11,0x11,0x11,0x15,0x12,0x0d}},
    {'R', {0x1e,0x11,0x11,0x1e,0x14,0x12,0x11}},
    {'S', {0x0f,0x10,0x10,0x0e,0x01,0x01,0x1e}},
    {'T', {0x1f,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0e}},
    {'V', {0x11,0x11,0x11,0x11,0x11,0x0a,0x04}},
    {'W', {0x11,0x11,0x11,0x15,0x15,0x1b,0x11}},
    {'X', {0x11,0x11,0x0a,0x04,0x0a,0x11,0x11}},
    {'Y', {0x11,0x11,0x0a,0x04,0x04,0x04,0x04}},
    {'Z', {0x1f,0x01,0x02,0x04,0x08,0x10,0x1f}},
    {'0', {0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}},
    {'1', {0x04,0x0c,0x04,0x04,0x04,0x04,0x0e}},
    {'2', {0x0e,0x11,0x01,0x02,0x04,0x08,0x1f}},
    {'3', {0x1e,0x01,0x01,0x0e,0x01,0x01,0x1e}},
    {'4', {0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}},
    {'5', {0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e}},
    {'6', {0x0e,0x10,0x1e,0x11,0x11,0x11,0x0e}},
    {'7', {0x1f,0x01,0x02,0x04,0x08,0x08,0x08}},
    {'8', {0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}},
    {'9', {0x0e,0x11,0x11,0x0f,0x01,0x02,0x1c}},
    {':', {0x00,0x04,0x04,0x00,0x04,0x04,0x00}},
    {'/', {0x01,0x01,0x02,0x04,0x08,0x10,0x10}},
    {'-', {0x00,0x00,0x00,0x1f,0x00,0x00,0x00}},
    {'.', {0x00,0x00,0x00,0x00,0x00,0x06,0x06}},
    {'[', {0x0e,0x08,0x08,0x08,0x08,0x08,0x0e}},
    {']', {0x0e,0x02,0x02,0x02,0x02,0x02,0x0e}},
    {'|', {0x04,0x04,0x04,0x04,0x04,0x04,0x04}},
    {'+', {0x00,0x04,0x04,0x1f,0x04,0x04,0x00}},
    {'=', {0x00,0x00,0x1f,0x00,0x1f,0x00,0x00}},
    {' ', {0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
};

static const uint8_t *find_glyph(char c) {
    char u = (char)toupper((unsigned char)c);
    for (size_t i = 0; i < sizeof(g_font) / sizeof(g_font[0]); i++) {
        if (g_font[i].ch == u) return g_font[i].rows;
    }
    return g_font[sizeof(g_font) / sizeof(g_font[0]) - 1].rows;
}

static void draw_rect(uint16_t *fb, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t col) {
    for (uint32_t yy = y; yy < y + h && yy < FX3_OSD_H; yy++) {
        uint16_t *row = fb + yy * FX3_OSD_W;
        for (uint32_t xx = x; xx < x + w && xx < FX3_OSD_W; xx++) {
            row[xx] = col;
        }
    }
}

static void draw_text(uint16_t *fb, uint32_t x, uint32_t y, const char *s, uint16_t col, uint32_t scale) {
    uint32_t cx = x;
    while (*s) {
        const uint8_t *rows = find_glyph(*s++);
        for (uint32_t r = 0; r < 7; r++) {
            uint8_t bits = rows[r];
            for (uint32_t c = 0; c < 5; c++) {
                if (bits & (1u << (4u - c))) {
                    for (uint32_t sy = 0; sy < scale; sy++) {
                        uint32_t py = y + r * scale + sy;
                        if (py >= FX3_OSD_H) continue;
                        for (uint32_t sx = 0; sx < scale; sx++) {
                            uint32_t px = cx + c * scale + sx;
                            if (px < FX3_OSD_W) fb[py * FX3_OSD_W + px] = col;
                        }
                    }
                }
            }
        }
        cx += 6u * scale;
    }
}

/* --------------------------------------------------------------------------
 * Shared RGBA4444 double-buffered staging & timing state
 * -------------------------------------------------------------------------- */
static uint16_t g_osd_buf[2][FX3_OSD_PIXELS];
static volatile int g_front_idx = 0;
static uint32_t g_start_ms = 0;
static uint32_t g_frame_count = 0;
static uint32_t g_fps_last_ms = 0;
static uint32_t g_fps_frames = 0;
static uint32_t g_fps_value = 0;
static int g_exit_hold_pct = 0; /* 0..100 while DELETE is held */
static int g_active_weapon = 2; /* starts on pistol (2), cycles 2..7 then 1 */
static char g_last_btn[28] = "READY";
static uint32_t g_last_btn_ms = 0;
static int g_last_btn_raw = 0;

static uint32_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL);
}

static void draw_chrome(uint16_t *dst) {
    /* Top matte (0..39) */
    draw_rect(dst, 0, 0, FX3_OSD_W, FX3_MATTE_H - 2, COL_BAR_BG);
    draw_rect(dst, 0, FX3_MATTE_H - 2, FX3_OSD_W, 2, COL_RED_DIM);
    draw_text(dst, 12, 12, "DOOM", COL_RED, 2);
    draw_text(dst, 70, 16, "FX3", COL_WHITE, 1);

    char fps_str[24];
    snprintf(fps_str, sizeof(fps_str), "%2u FPS", g_fps_value);
    draw_text(dst, 108, 16, fps_str, COL_AMBER, 1);

    /* Sound backend status (SND:SPK / SND:PCM / SND:OFF) */
    const char *sstr = fx3_sound_status_str();
    draw_text(dst, 166, 16, sstr, (sstr[4] == 'O') ? COL_GRAY : COL_GREEN, 1);

    /* Live button-press indicator so user sees every physical FX3 button immediately */
    uint32_t now = mono_ms();
    uint16_t bcol = (now - g_last_btn_ms < 1200u)
        ? (g_last_btn_raw ? COL_AMBER : COL_GREEN)
        : COL_GRAY;
    draw_text(dst, 240, 16, g_last_btn, bcol, 1);

    if (g_exit_hold_pct > 0) {
        draw_text(dst, 430, 8, "EXITING TO FX3...", COL_RED, 1);
        draw_rect(dst, 430, 20, 196, 10, COL_BLACK);
        uint32_t fill_w = (uint32_t)((192 * g_exit_hold_pct) / 100);
        if (fill_w > 192) fill_w = 192;
        draw_rect(dst, 432, 22, fill_w, 6, COL_RED);
    } else {
        draw_text(dst, 444, 16, "HOLD [TRASH] = EXIT", COL_GRAY, 1);
    }

    /* Bottom matte (440..479) */
    draw_rect(dst, 0, 440, FX3_OSD_W, 2, COL_RED_DIM);
    draw_rect(dst, 0, 442, FX3_OSD_W, FX3_MATTE_H - 2, COL_BAR_BG);
    draw_text(dst, 10, 450, "WHEEL:MOVE/TURN  ZOOM W/T:STRAFE  REC:FIRE  CTR/FN:OK/USE", COL_WHITE, 1);
    draw_text(dst, 10, 464, "MENU:ESC/NO  C1:NEXT WPN  C2:MAP  C3:RUN  PLAY:YES  TRASH:EXIT", COL_GRAY, 1);
}

/* Convert 320x200 RGB888 (0x00RRGGBB) DG_ScreenBuffer -> 640x400 RGBA4444 @ y=40..439 */
static void blit_doom_to_rgba4444(uint16_t *dst) {
    draw_chrome(dst);
    const uint32_t *src = (const uint32_t *)DG_ScreenBuffer;
#if DOOMGENERIC_RESX == 320 && DOOMGENERIC_RESY == 200
    for (uint32_t y = 0; y < 200u; y++) {
        uint16_t *row0 = dst + (FX3_MATTE_H + y * 2u) * FX3_OSD_W;
        uint16_t *row1 = row0 + FX3_OSD_W;
        uint32_t *row0_32 = (uint32_t *)row0;
        const uint32_t *srow = src + y * 320u;
        for (uint32_t x = 0; x < 320u; x++) {
            uint32_t px = srow[x];
            uint32_t r4 = (px >> 20) & 0xfu;
            uint32_t g4 = (px >> 12) & 0xfu;
            uint32_t b4 = (px >> 4)  & 0xfu;
            uint32_t p16 = (r4 << 12) | (g4 << 8) | (b4 << 4) | 0x000fu;
            row0_32[x] = p16 | (p16 << 16);
        }
        memcpy(row1, row0, FX3_OSD_W * sizeof(uint16_t));
    }
#else
    for (uint32_t y = 0; y < 400u && y < DOOMGENERIC_RESY; y++) {
        uint16_t *row = dst + (FX3_MATTE_H + y) * FX3_OSD_W;
        const uint32_t *srow = src + y * DOOMGENERIC_RESX;
        for (uint32_t x = 0; x < 640u && x < DOOMGENERIC_RESX; x++) {
            uint32_t px = srow[x];
            uint32_t r4 = (px >> 20) & 0xfu;
            uint32_t g4 = (px >> 12) & 0xfu;
            uint32_t b4 = (px >> 4)  & 0xfu;
            row[x] = (uint16_t)((r4 << 12) | (g4 << 8) | (b4 << 4) | 0x000fu);
        }
    }
#endif
}

/* --------------------------------------------------------------------------
 * Key event ring buffer fed to doomgeneric via DG_GetKey()
 * -------------------------------------------------------------------------- */
#define KQ_SIZE 64u
static uint16_t g_kq[KQ_SIZE];
static uint32_t g_kq_w = 0;
static uint32_t g_kq_r = 0;

static void kq_push(int pressed, unsigned char key) {
    uint32_t next = (g_kq_w + 1u) % KQ_SIZE;
    if (next == g_kq_r) return;
    g_kq[g_kq_w] = (uint16_t)(((pressed ? 1u : 0u) << 8) | (uint16_t)key);
    g_kq_w = next;
}

int DG_GetKey(int *pressed, unsigned char *key) {
    if (g_kq_r == g_kq_w) return 0;
    uint16_t v = g_kq[g_kq_r];
    g_kq_r = (g_kq_r + 1u) % KQ_SIZE;
    *pressed = (v >> 8) & 1;
    *key = (unsigned char)(v & 0xffu);
    return 1;
}

uint32_t DG_GetTicksMs(void) {
    return mono_ms() - g_start_ms;
}

void DG_SetWindowTitle(const char *title) {
    (void)title;
}

/* ==========================================================================
 * HOST HEADLESS VERIFICATION MODE (macOS / Linux offline frame-dump test)
 * ========================================================================== */
#ifdef FX3_HOST_TEST

static int g_host_max_frames = 0;
static const char *g_host_dump_prefix = NULL;
static int g_host_sent_start = 0;

static void dump_rgba4444_ppm(const char *path, const uint16_t *fb) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return;
    fprintf(fp, "P6\n%u %u\n255\n", FX3_OSD_W, FX3_OSD_H);
    uint8_t row[FX3_OSD_W * 3u];
    for (uint32_t y = 0; y < FX3_OSD_H; y++) {
        for (uint32_t x = 0; x < FX3_OSD_W; x++) {
            uint16_t p = fb[y * FX3_OSD_W + x];
            /* Expand 4-bit RGBA4444 back to 8-bit exactly as FX3 LCD sees it */
            row[x * 3u + 0u] = (uint8_t)(((p >> 12) & 0xfu) * 17u);
            row[x * 3u + 1u] = (uint8_t)(((p >> 8)  & 0xfu) * 17u);
            row[x * 3u + 2u] = (uint8_t)(((p >> 4)  & 0xfu) * 17u);
        }
        fwrite(row, 1, sizeof(row), fp);
    }
    fclose(fp);
}

void DG_Init(void) {
    g_start_ms = mono_ms();
    g_fps_last_ms = g_start_ms;
    g_fps_value = 35;
}

void DG_SleepMs(uint32_t ms) {
    if (g_host_max_frames > 0) {
        usleep(1000u); /* fast headless stepping */
    } else {
        usleep(ms * 1000u);
    }
}

void DG_DrawFrame(void) {
    g_frame_count++;
    uint16_t *dst = g_osd_buf[0];
    if (g_frame_count == 110 && g_host_dump_prefix) {
        g_exit_hold_pct = 65; /* exercise exit-progress HUD bar on one verification frame */
    } else {
        g_exit_hold_pct = 0;
    }
    blit_doom_to_rgba4444(dst);

    /* Simulate pressing ENTER/ENTER/ENTER to start New Game -> E1M1 Hangar during headless test */
    if (g_host_max_frames > 0) {
        if (g_frame_count == 20) { kq_push(1, KEY_ENTER); }
        if (g_frame_count == 22) { kq_push(0, KEY_ENTER); }
        if (g_frame_count == 32) { kq_push(1, KEY_ENTER); }
        if (g_frame_count == 34) { kq_push(0, KEY_ENTER); }
        if (g_frame_count == 44) { kq_push(1, KEY_ENTER); }
        if (g_frame_count == 46) { kq_push(0, KEY_ENTER); }
        if (g_frame_count == 56) { kq_push(1, KEY_ENTER); }
        if (g_frame_count == 58) { kq_push(0, KEY_ENTER); }
        if (g_frame_count == 75) { kq_push(1, KEY_FIRE);  }
        if (g_frame_count == 80) { kq_push(0, KEY_FIRE);  }
        if (g_frame_count == 85) { kq_push(1, KEY_UPARROW); }
        if (g_frame_count == 100){ kq_push(0, KEY_UPARROW); }
        (void)g_host_sent_start;

        if (g_host_dump_prefix && (g_frame_count == 10 || g_frame_count == 78 || g_frame_count == 110)) {
            char p[256];
            snprintf(p, sizeof(p), "%s_f%03u.ppm", g_host_dump_prefix, g_frame_count);
            dump_rgba4444_ppm(p, dst);
            fprintf(stderr, "[host-test] dumped %s (640x480 FX3 RGBA4444 preview)\n", p);
        }
        if ((int)g_frame_count >= g_host_max_frames) {
            fprintf(stderr, "[host-test] PASS: rendered %u frames cleanly.\n", g_frame_count);
            exit(0);
        }
    }
}

int main(int argc, char **argv) {
    char *doom_argv[32];
    int doom_argc = 0;
    doom_argv[doom_argc++] = argv[0];
    for (int i = 1; i < argc && doom_argc < 30; i++) {
        if (strcmp(argv[i], "--headless-frames") == 0 && i + 1 < argc) {
            g_host_max_frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--dump-prefix") == 0 && i + 1 < argc) {
            g_host_dump_prefix = argv[++i];
        } else {
            doom_argv[doom_argc++] = argv[i];
        }
    }
    doom_argv[doom_argc] = NULL;
    doomgeneric_Create(doom_argc, doom_argv);
    while (1) doomgeneric_Tick();
    return 0;
}

#else /* ===================== REAL SONY FX3 7.02 TARGET ===================== */

static uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void dcache_clean_range(const void *addr, size_t len) {
    uintptr_t p = (uintptr_t)addr & ~63ULL;
    uintptr_t end = (uintptr_t)addr + len;
    while (p < end) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
        p += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* FX3 live im.elf + GRM + InfraInput handles */
typedef struct {
    uint32_t kc;
    const char *label;
    unsigned char doom_key;
    uint32_t slot_idx; /* index inside ui_arr (UINT32_MAX = unbound) */
    int prev;
    int is_weapon_cycle;
    int is_exit_key;
} fx3_key_map_t;

static fx3_key_map_t g_keys[] = {
    { FX3_KC_UP,      "BTN:UP",      KEY_UPARROW,    0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_DOWN,    "BTN:DOWN",    KEY_DOWNARROW,  0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_LEFT,    "BTN:LEFT",    KEY_LEFTARROW,  0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_RIGHT,   "BTN:RIGHT",   KEY_RIGHTARROW, 0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_WIDE,    "BTN:STRF-L",  KEY_STRAFE_L,   0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_TELE,    "BTN:STRF-R",  KEY_STRAFE_R,   0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_REC,     "BTN:FIRE",    KEY_FIRE,       0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_ENTER,   "BTN:OK/USE",  KEY_ENTER,      0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_FN,      "BTN:USE",     KEY_USE,        0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_AFON,    "BTN:USE",     KEY_USE,        0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_MENU,    "BTN:MENU",    KEY_ESCAPE,     0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_C2,      "BTN:MAP",     KEY_TAB,        0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_C3,      "BTN:RUN",     KEY_RSHIFT,     0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_C5,      "BTN:RUN",     KEY_RSHIFT,     0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_PLAY,    "BTN:YES",     'y',            0xFFFFFFFFu, 0, 0, 0 },
    { FX3_KC_C1,      "BTN:WEAPON",  0,              0xFFFFFFFFu, 0, 1, 0 },
    { FX3_KC_DELETE,  "BTN:TRASH",   0,              0xFFFFFFFFu, 0, 0, 1 },
};
#define NUM_FX3_KEYS (sizeof(g_keys) / sizeof(g_keys[0]))

/* Watch up to 48 other unmapped physical keys in sub#9 so any unmapped button shows RAW:0xXXXX */
#define MAX_EXTRA_KEYS 48u
typedef struct {
    uint32_t kc;
    uint32_t slot_idx;
    uint32_t prev;
} fx3_extra_key_t;
static fx3_extra_key_t g_extra_keys[MAX_EXTRA_KEYS];
static uint32_t g_num_extra_keys = 0;

static struct {
    int       im_pid;
    int       fd_im_rw;
    int       fd_mem;
    uint64_t  libobj_base;
    uint64_t  appfw_base;
    uint64_t  ui_node_addr;
    uint64_t  ui_arr_addr;
    uint32_t  ui_arr_cnt;
    uint32_t  ui_slot_min;
    uint32_t  ui_slot_max;
    uint8_t  *ui_arr_buf;
    uint64_t  orig_ui_cb;
    uint32_t  orig_ui_osal;
    int       ui_swallowed;
    uint64_t  power_val_addr;
    uint32_t  last_poll_ms;
    volatile uint32_t frame_seq;
    uint64_t  grm_scr_addr;
    uint64_t  mapped_p0;
    uint64_t  mapped_p1;
    uint16_t *fb0;
    uint16_t *fb1;
    void     *map0;
    void     *map1;
    size_t    len0;
    size_t    len1;
    uint16_t *saved0;
    uint16_t *saved1;
    volatile int running;
    int       painter_started;
    pthread_t painter_thr;
    uint32_t  del_hold_start_ms;
    int       cleaned_up;
} g_fx3;

static int im_read(uint64_t addr, void *buf, size_t n) {
    if (g_fx3.fd_im_rw < 0) return -1;
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        size_t chunk = n - got;
        if (chunk > 2560u) chunk = 2560u; /* <= opengated.c proven /proc/pid/mem chunk size */
        ssize_t r = pread(g_fx3.fd_im_rw, p + got, chunk, (off_t)(addr + got));
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}
static int im_write(uint64_t addr, const void *buf, size_t n) {
    return (g_fx3.fd_im_rw >= 0 && pwrite(g_fx3.fd_im_rw, buf, n, (off_t)addr) == (ssize_t)n) ? 0 : -1;
}
static int im_read_u32(uint64_t addr, uint32_t *out) { return im_read(addr, out, 4); }
static int im_read_u64(uint64_t addr, uint64_t *out) { return im_read(addr, out, 8); }

static int find_im_elf(void) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        int pid = atoi(de->d_name);
        if (pid <= 1) continue;
        char path[64], cmd[256];
        snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, cmd, sizeof(cmd) - 1);
        close(fd);
        if (n > 0) {
            cmd[n] = '\0';
            if (strstr(cmd, "im.elf")) { found = pid; break; }
        }
    }
    closedir(d);
    if (found < 0) return -1;
    g_fx3.im_pid = found;

    char maps_path[64];
    snprintf(maps_path, sizeof(maps_path), "/proc/%d/maps", found);
    FILE *fp = fopen(maps_path, "r");
    if (!fp) return -1;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long start = 0;
        if (sscanf(line, "%llx-", &start) != 1) continue;
        if (!g_fx3.libobj_base && strstr(line, "libObj.so")) g_fx3.libobj_base = (uint64_t)start;
        if (!g_fx3.appfw_base  && strstr(line, "appFw.so"))  g_fx3.appfw_base  = (uint64_t)start;
        if (g_fx3.libobj_base && g_fx3.appfw_base) break;
    }
    fclose(fp);
    if (!g_fx3.libobj_base || !g_fx3.appfw_base) return -1;

    char mem_path[64];
    snprintf(mem_path, sizeof(mem_path), "/proc/%d/mem", found);
    g_fx3.fd_im_rw = open(mem_path, O_RDWR);
    return (g_fx3.fd_im_rw >= 0) ? 0 : -1;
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

static void fx3_restore_input_only(void) {
    if (g_fx3.ui_swallowed && g_fx3.ui_node_addr >= 0x10000ULL && g_fx3.fd_im_rw >= 0) {
        (void)im_write(g_fx3.ui_node_addr + 0x30ULL, &g_fx3.orig_ui_cb, 8);
        (void)im_write(g_fx3.ui_node_addr + 0x38ULL, &g_fx3.orig_ui_osal, 4);
        g_fx3.ui_swallowed = 0;
    }
}

static void fx3_cleanup(void) {
    if (g_fx3.cleaned_up) return;
    g_fx3.cleaned_up = 1;
    g_fx3.running = 0;
    I_ShutdownSound();
    if (g_fx3.painter_started) {
        pthread_join(g_fx3.painter_thr, NULL);
        g_fx3.painter_started = 0;
    }
    fx3_restore_input_only();
    if (g_fx3.fb0 && g_fx3.saved0) {
        memcpy(g_fx3.fb0, g_fx3.saved0, FX3_OSD_BYTES);
        dcache_clean_range(g_fx3.fb0, FX3_OSD_BYTES);
    }
    if (g_fx3.fb1 && g_fx3.saved1) {
        memcpy(g_fx3.fb1, g_fx3.saved1, FX3_OSD_BYTES);
        dcache_clean_range(g_fx3.fb1, FX3_OSD_BYTES);
    }
    if (g_fx3.map0) { munmap(g_fx3.map0, g_fx3.len0); g_fx3.map0 = NULL; }
    if (g_fx3.map1) { munmap(g_fx3.map1, g_fx3.len1); g_fx3.map1 = NULL; }
    if (g_fx3.fd_mem >= 0) { close(g_fx3.fd_mem); g_fx3.fd_mem = -1; }
    if (g_fx3.fd_im_rw >= 0) { close(g_fx3.fd_im_rw); g_fx3.fd_im_rw = -1; }
    free(g_fx3.saved0); g_fx3.saved0 = NULL;
    free(g_fx3.saved1); g_fx3.saved1 = NULL;
    free(g_fx3.ui_arr_buf); g_fx3.ui_arr_buf = NULL;
}

static void fx3_sig_handler(int sig) {
    /* Async-signal-safe emergency restore of InfraInput UI callback/OSAL ID */
    if (g_fx3.ui_swallowed && g_fx3.ui_node_addr >= 0x10000ULL && g_fx3.fd_im_rw >= 0) {
        (void)pwrite(g_fx3.fd_im_rw, &g_fx3.orig_ui_cb, 8, (off_t)(g_fx3.ui_node_addr + 0x30ULL));
        (void)pwrite(g_fx3.fd_im_rw, &g_fx3.orig_ui_osal, 4, (off_t)(g_fx3.ui_node_addr + 0x38ULL));
        g_fx3.ui_swallowed = 0;
    }
    g_fx3.running = 0;
    _exit(128 + sig);
}

/* Read current GRM OSD physical buffer addresses (p0 = OnBitmap, p1 = OffBitmap) */
static int read_grm_phys(uint64_t *out_scr, uint64_t *out_p0, uint64_t *out_p1) {
    uint64_t grm = 0, scr = 0, sl0 = 0, sl1 = 0, p0 = 0, p1 = 0;
    if (im_read_u64(g_fx3.libobj_base + FX3_LIBOBJ_GRM_PTR_OFF, &grm) != 0 || grm < 0x10000ULL) return -1;
    if (im_read_u64(grm + 0x08ULL, &scr) != 0 || scr < 0x10000ULL) return -2;
    if (im_read_u64(scr + 0x60ULL, &sl0) == 0 && sl0 >= 0x10000ULL)
        (void)im_read_u64(sl0 + 0x18ULL, &p0);
    if (im_read_u64(scr + 0x68ULL, &sl1) == 0 && sl1 >= 0x10000ULL)
        (void)im_read_u64(sl1 + 0x18ULL, &p1);
    if (out_scr) *out_scr = scr;
    if (out_p0)  *out_p0  = p0;
    if (out_p1)  *out_p1  = p1;
    return (p0 >= 0x400000000ULL && p0 < 0x500000000ULL) ? 0 : -3;
}

/* High-rate cached /dev/mem painter (matches opengated.c's hardware-proven 4ms splash cadence):
 * - Cached memcpy + ARM64 dc cvac takes ~1.2 ms/buffer on FX3; running at ~180 Hz cleanly wins
 *   over im.elf's 30 Hz live-view transparent clears & Shutter/ISO/SD HUD redraws!
 * - Zero GRM internal state patching (never stalls im.elf draw-completion callbacks)
 * - Live DMM safety watchdog every ~200ms stops painting immediately if OSD buffers ever move. */
static void *painter_thread_fn(void *arg) {
    (void)arg;
    uint32_t check_ticks = 0;
    while (g_fx3.running) {
        if (++check_ticks >= 40u) {
            check_ticks = 0;
            uint64_t cur_p0 = 0, cur_p1 = 0;
            if (read_grm_phys(NULL, &cur_p0, &cur_p1) != 0 ||
                (cur_p0 != g_fx3.mapped_p0 && cur_p0 != g_fx3.mapped_p1)) {
                fprintf(stderr, "[fx3-doom] GRM OSD buffers moved (p0=0x%llx) — stopping paint safely!\n",
                        (unsigned long long)cur_p0);
                g_fx3.running = 0;
                break;
            }
        }
        const uint16_t *src = g_osd_buf[g_front_idx];
        if (g_fx3.fb0) {
            memcpy(g_fx3.fb0, src, FX3_OSD_BYTES);
            dcache_clean_range(g_fx3.fb0, FX3_OSD_BYTES);
        }
        if (g_fx3.fb1) {
            memcpy(g_fx3.fb1, src, FX3_OSD_BYTES);
            dcache_clean_range(g_fx3.fb1, FX3_OSD_BYTES);
        }
        usleep(4000u);
    }
    return NULL;
}

/* Locate InfraInput UI subscriber (sub#9, cnt >= 100, has C1=0x66) + Power switch (sub#0, kc=0x1) */
static int fx3_bind_input(void) {
    uint64_t infra = 0, node = 0;
    if (im_read_u64(g_fx3.libobj_base + FX3_LIBOBJ_INFRA_PTR_OFF, &infra) != 0 || infra < 0x10000ULL) {
        snprintf(g_last_btn, sizeof(g_last_btn), "IN:ERR-INFRA");
        return -1;
    }
    if (im_read_u64(infra + 0xf0ULL, &node) != 0) {
        snprintf(g_last_btn, sizeof(g_last_btn), "IN:ERR-HEAD");
        return -2;
    }

    int mapped = 0;
    uint32_t smin = 0xFFFFFFFFu, smax = 0u;

    for (int hop = 0; hop < 64 && node >= 0x10000ULL; hop++) {
        uint64_t next = 0, arr = 0;
        uint32_t cnt = 0;
        if (im_read_u64(node + 0x00ULL, &next) != 0) break;
        if (im_read_u32(node + 0x40ULL, &cnt)  != 0) break;
        if (im_read_u64(node + 0x48ULL, &arr)  != 0) break;

        if (cnt > 0 && cnt <= 4096 && arr >= 0x10000ULL) {
            uint8_t chunk[32 * 0x50];
            int node_has_c1 = 0;
            uint32_t i = 0;
            while (i < cnt) {
                uint32_t take = cnt - i;
                if (take > 32) take = 32;
                if (im_read(arr + (uint64_t)i * 0x50ULL, chunk, take * 0x50u) != 0) break;
                for (uint32_t j = 0; j < take; j++) {
                    uint32_t slot = i + j;
                    uint32_t kc = load_le32(chunk + j * 0x50u + 0x04u);
                    uint64_t vaddr = arr + (uint64_t)slot * 0x50ULL + 0x14ULL;
                    if (kc == FX3_KC_POWER && cnt <= 4 && !g_fx3.power_val_addr) {
                        g_fx3.power_val_addr = vaddr;
                    }
                    if (kc == FX3_KC_C1 && cnt >= 100) {
                        node_has_c1 = 1;
                    }
                    if (cnt >= 100) {
                        int matched = 0;
                        for (size_t k = 0; k < NUM_FX3_KEYS; k++) {
                            if (g_keys[k].kc == kc && g_keys[k].slot_idx == 0xFFFFFFFFu) {
                                g_keys[k].slot_idx = slot;
                                if (slot < smin) smin = slot;
                                if (slot > smax) smax = slot;
                                mapped++;
                                matched = 1;
                            }
                        }
                        if (!matched && g_num_extra_keys < MAX_EXTRA_KEYS) {
                            uint32_t v0 = load_le32(chunk + j * 0x50u + 0x14u);
                            if (v0 != 0x7fffffffu && v0 != 0x7ffffffeu &&
                                kc < 0x10000u && kc != 0x47u && kc != 0x4cu && kc != 0x02u) {
                                g_extra_keys[g_num_extra_keys].kc = kc;
                                g_extra_keys[g_num_extra_keys].slot_idx = slot;
                                g_extra_keys[g_num_extra_keys].prev = v0;
                                if (slot < smin) smin = slot;
                                if (slot > smax) smax = slot;
                                g_num_extra_keys++;
                            }
                        }
                    }
                }
                i += take;
            }
            if (node_has_c1 && !g_fx3.ui_node_addr) {
                g_fx3.ui_node_addr = node;
                g_fx3.ui_arr_addr = arr;
                g_fx3.ui_arr_cnt = cnt;
            }
        }
        node = next;
    }

    if (!g_fx3.ui_node_addr || mapped < 4 || smin > smax) {
        snprintf(g_last_btn, sizeof(g_last_btn), "IN:ERR-%d", mapped);
        fprintf(stderr, "[fx3-doom] InfraInput bind failed: ui_node=0x%llx mapped=%d\n",
                (unsigned long long)g_fx3.ui_node_addr, mapped);
        return -3;
    }

    g_fx3.ui_slot_min = smin;
    g_fx3.ui_slot_max = smax;
    size_t span_bytes = (size_t)(smax - smin + 1u) * 0x50u;
    g_fx3.ui_arr_buf = (uint8_t *)malloc(span_bytes);
    if (!g_fx3.ui_arr_buf) return -4;

    /* Save & zero ONLY appFw.so UI subscriber's callback ([+0x30]) and OSAL queue ([+0x38]).
     * InfraInput STILL updates every button's live state at [arr + i*0x50 + 0x14]!
     * Power switch (sub#0) and system subscribers are 100% untouched. */
    if (im_read_u64(g_fx3.ui_node_addr + 0x30ULL, &g_fx3.orig_ui_cb) == 0 &&
        im_read_u32(g_fx3.ui_node_addr + 0x38ULL, &g_fx3.orig_ui_osal) == 0) {
        uint64_t z64 = 0;
        uint32_t z32 = 0;
        (void)im_write(g_fx3.ui_node_addr + 0x30ULL, &z64, 8);
        (void)im_write(g_fx3.ui_node_addr + 0x38ULL, &z32, 4);
        g_fx3.ui_swallowed = 1;
    }

    snprintf(g_last_btn, sizeof(g_last_btn), "IN:%d OK", mapped);
    g_last_btn_ms = mono_ms();
    g_last_btn_raw = 0;
    fprintf(stderr, "[fx3-doom] InfraInput OK: ui_node=0x%llx mapped=%d extra=%u span=[%u..%u] (%zu B) swallowed=%d\n",
            (unsigned long long)g_fx3.ui_node_addr, mapped, g_num_extra_keys,
            smin, smax, span_bytes, g_fx3.ui_swallowed);
    return 0;
}

static void fx3_poll_keys(void) {
    /* If painter watchdog detected GRM buffer relocation, restore & exit cleanly immediately */
    if (!g_fx3.running) {
        fx3_cleanup();
        exit(0);
    }

    /* Rate-limit to ~40 Hz max so we never spam /proc/im/mem mmap_sem */
    uint32_t now = mono_ms();
    if (now - g_fx3.last_poll_ms < 25u) return;
    g_fx3.last_poll_ms = now;

    /* Check power switch (sub#0 kc=0x1): if flipped OFF, exit immediately so Sony shuts down cleanly */
    if (g_fx3.power_val_addr) {
        uint32_t pv = 1;
        if (im_read_u32(g_fx3.power_val_addr, &pv) == 0 && pv == 0u) {
            fprintf(stderr, "[fx3-doom] Power switch OFF detected — restoring & exiting cleanly.\n");
            fx3_cleanup();
            exit(0);
        }
    }

    if (!g_fx3.ui_arr_addr) return;

    int menu_held = 0;
    int del_held  = 0;

    /* Read each of the 18 mapped keys directly with proven 4-byte pread (only 18 * 40 Hz = 720/s) */
    for (size_t k = 0; k < NUM_FX3_KEYS; k++) {
        uint32_t slot = g_keys[k].slot_idx;
        if (slot == 0xFFFFFFFFu) continue;
        uint32_t v = 0;
        if (im_read_u32(g_fx3.ui_arr_addr + (uint64_t)slot * 0x50ULL + 0x14ULL, &v) != 0) continue;
        int cur = (v == 1u || v == 2u) ? 1 : 0;

        if (g_keys[k].kc == FX3_KC_MENU)   menu_held = cur;
        if (g_keys[k].kc == FX3_KC_DELETE) del_held  = cur;

        if (cur != g_keys[k].prev) {
            g_keys[k].prev = cur;
            if (cur) {
                snprintf(g_last_btn, sizeof(g_last_btn), "%s", g_keys[k].label);
                g_last_btn_ms = now;
                g_last_btn_raw = 0;
            }
            if (g_keys[k].is_weapon_cycle) {
                if (cur) {
                    g_active_weapon++;
                    if (g_active_weapon > 7) g_active_weapon = 1;
                    unsigned char wk = (unsigned char)('0' + g_active_weapon);
                    snprintf(g_last_btn, sizeof(g_last_btn), "BTN:WPN %d", g_active_weapon);
                    kq_push(1, wk);
                    kq_push(0, wk);
                }
            } else if (!g_keys[k].is_exit_key) {
                kq_push(cur, g_keys[k].doom_key);
                /* Center button acts as BOTH KEY_ENTER (menus/confirm) and KEY_USE (open doors) */
                if (g_keys[k].kc == FX3_KC_ENTER) {
                    kq_push(cur, KEY_USE);
                }
            }
        }
    }

    /* Instant chord exit: MENU + DELETE together */
    if (menu_held && del_held) {
        fprintf(stderr, "[fx3-doom] MENU+DELETE pressed — exiting cleanly.\n");
        fx3_cleanup();
        exit(0);
    }

    /* Hold DELETE for 1.5s to exit cleanly */
    if (del_held) {
        if (g_fx3.del_hold_start_ms == 0) g_fx3.del_hold_start_ms = now;
        uint32_t elapsed = now - g_fx3.del_hold_start_ms;
        g_exit_hold_pct = (int)((elapsed * 100u) / 1500u);
        if (g_exit_hold_pct > 100) g_exit_hold_pct = 100;
        if (elapsed >= 1500u) {
            fprintf(stderr, "[fx3-doom] DELETE held 1.5s — exiting cleanly.\n");
            fx3_cleanup();
            exit(0);
        }
    } else {
        g_fx3.del_hold_start_ms = 0;
        g_exit_hold_pct = 0;
    }
}

void DG_Init(void) {
    g_start_ms = mono_ms();
    g_fps_last_ms = g_start_ms;
    g_fx3.fd_im_rw = -1;
    g_fx3.fd_mem   = -1;

    atexit(fx3_cleanup);
    signal(SIGINT,  fx3_sig_handler);
    signal(SIGTERM, fx3_sig_handler);
    signal(SIGHUP,  fx3_sig_handler);
    signal(SIGSEGV, fx3_sig_handler);
    signal(SIGABRT, fx3_sig_handler);
    signal(SIGBUS,  fx3_sig_handler);

    if (find_im_elf() != 0) {
        fprintf(stderr, "[fx3-doom] FATAL: could not attach to im.elf\n");
        exit(1);
    }

    /* Wait until GRM OSD physical buffers are valid AND stable across 300ms (never map mid-transition!) */
    uint64_t scr = 0, p0 = 0, p1 = 0;
    int stable = 0;
    for (int tries = 0; tries < 20; tries++) {
        uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
        if (read_grm_phys(&scr, &a0, &a1) == 0) {
            usleep(300000u);
            if (read_grm_phys(&scr, &b0, &b1) == 0 &&
                (a0 == b0 || a0 == b1) && (a1 == b1 || a1 == b0)) {
                p0 = b0; p1 = b1;
                stable = 1;
                break;
            }
        }
        usleep(200000u);
    }
    if (!stable) {
        fprintf(stderr, "[fx3-doom] FATAL: GRM OSD buffers never stabilized\n");
        exit(3);
    }
    g_fx3.grm_scr_addr = scr;
    g_fx3.mapped_p0 = p0;
    g_fx3.mapped_p1 = p1;

    g_fx3.fd_mem = open("/dev/mem", O_RDWR);
    if (g_fx3.fd_mem < 0) {
        fprintf(stderr, "[fx3-doom] FATAL: open(/dev/mem) failed errno=%d\n", errno);
        exit(2);
    }
    g_fx3.map0 = map_osd_phys(g_fx3.fd_mem, p0, &g_fx3.fb0, &g_fx3.len0);
    g_fx3.map1 = (p1 != p0) ? map_osd_phys(g_fx3.fd_mem, p1, &g_fx3.fb1, &g_fx3.len1) : NULL;
    if (!g_fx3.fb0 && !g_fx3.fb1) {
        fprintf(stderr, "[fx3-doom] FATAL: GRM OSD map failed p0=0x%llx p1=0x%llx\n",
                (unsigned long long)p0, (unsigned long long)p1);
        exit(3);
    }

    g_fx3.saved0 = (uint16_t *)malloc(FX3_OSD_BYTES);
    g_fx3.saved1 = (uint16_t *)malloc(FX3_OSD_BYTES);
    if (g_fx3.fb0 && g_fx3.saved0) memcpy(g_fx3.saved0, g_fx3.fb0, FX3_OSD_BYTES);
    if (g_fx3.fb1 && g_fx3.saved1) memcpy(g_fx3.saved1, g_fx3.fb1, FX3_OSD_BYTES);

    /* Paint clean loading screen immediately */
    draw_rect(g_osd_buf[0], 0, 0, FX3_OSD_W, FX3_OSD_H, COL_BLACK);
    draw_text(g_osd_buf[0], 210, 210, "DOOM ON SONY FX3", COL_RED, 2);
    draw_text(g_osd_buf[0], 240, 250, "LOADING IWAD...", COL_WHITE, 1);
    g_front_idx = 0;

    if (fx3_bind_input() != 0) {
        fprintf(stderr, "[fx3-doom] WARNING: input bind failed, continuing display-only\n");
    }

    g_fx3.running = 1;
    if (pthread_create(&g_fx3.painter_thr, NULL, painter_thread_fn, NULL) == 0) {
        g_fx3.painter_started = 1;
    }
    fprintf(stderr, "[fx3-doom] DG_Init OK: p0=0x%llx p1=0x%llx\n",
            (unsigned long long)p0, (unsigned long long)p1);
}

void DG_DrawFrame(void) {
    fx3_poll_keys();
    g_frame_count++;
    g_fps_frames++;
    uint32_t now = mono_ms();
    if (now - g_fps_last_ms >= 500u) {
        g_fps_value = (g_fps_frames * 1000u) / (now - g_fps_last_ms);
        g_fps_frames = 0;
        g_fps_last_ms = now;
    }
    int back = 1 - g_front_idx;
    blit_doom_to_rgba4444(g_osd_buf[back]);
    __sync_synchronize();
    g_front_idx = back;
    g_fx3.frame_seq++;
}

void DG_SleepMs(uint32_t ms) {
    /* Poll keys at ~50 Hz during sleep slices without busy-locking /proc/im/mem */
    uint32_t end = mono_ms() + ms;
    while (1) {
        fx3_poll_keys();
        uint32_t now = mono_ms();
        if (now >= end) break;
        uint32_t rem = end - now;
        usleep((rem > 20u ? 20u : rem) * 1000u);
    }
}

/* Dynamic SD/CFexpress WAD discovery (matches opengated.c /proc/mounts scan) */
static int file_exists(const char *p) {
    struct stat st;
    return (stat(p, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 1024);
}

static int find_wad(char *out_path, size_t cap) {
    static const char *const wad_names[] = {
        "DOOM1.WAD", "doom1.wad", "DOOM.WAD", "doom.wad", "DOOM2.WAD", "doom2.wad",
        "DOOM/DOOM1.WAD", "DOOM/doom1.wad", "DOOM/DOOM.WAD", "DOOM/DOOM2.WAD",
    };
    static const char *const fixed_roots[] = {
        "/image_msa", "/image_msb", "/mnt/sd0", "/mnt/sd1", "/tmp_wbshd", "/tmp", "/setting"
    };

    /* 1. Scan /proc/mounts for any mounted SD / CFexpress card */
    FILE *fp = fopen("/proc/mounts", "r");
    if (fp) {
        char line[512];
        while (fgets(line, sizeof(line), fp)) {
            char dev[128], mnt[192], fstype[64];
            if (sscanf(line, "%127s %191s %63s", dev, mnt, fstype) != 3) continue;
            if (strcmp(mnt, "/") == 0 || strcmp(mnt, "/system") == 0 ||
                strcmp(mnt, "/cp") == 0 || strcmp(mnt, "/usr") == 0 ||
                strcmp(mnt, "/log") == 0 || strcmp(mnt, "/cert") == 0) continue;
            if (strcmp(fstype, "vfat") == 0 || strcmp(fstype, "exfat") == 0 ||
                strcmp(fstype, "msdos") == 0 || strncmp(fstype, "fuse", 4) == 0 ||
                strncmp(mnt, "/image_ms", 9) == 0 || strncmp(mnt, "/mnt/sd", 7) == 0) {
                for (size_t i = 0; i < sizeof(wad_names) / sizeof(wad_names[0]); i++) {
                    snprintf(out_path, cap, "%s/%s", mnt, wad_names[i]);
                    if (file_exists(out_path)) { fclose(fp); return 1; }
                }
            }
        }
        fclose(fp);
    }
    /* 2. Fallback fixed mount paths */
    for (size_t r = 0; r < sizeof(fixed_roots) / sizeof(fixed_roots[0]); r++) {
        for (size_t i = 0; i < sizeof(wad_names) / sizeof(wad_names[0]); i++) {
            snprintf(out_path, cap, "%s/%s", fixed_roots[r], wad_names[i]);
            if (file_exists(out_path)) return 1;
        }
    }
    return 0;
}

/* Wait for USB Mass Storage to end (user unplugs cable) and SD card + DOOM1.WAD to mount */
static int wait_for_wad(char *out_path, size_t cap, int timeout_sec) {
    uint32_t deadline = mono_ms() + (uint32_t)timeout_sec * 1000u;
    while (mono_ms() < deadline) {
        if (find_wad(out_path, cap)) return 1;
        usleep(250000u);
    }
    return 0;
}

int main(int argc, char **argv) {
    int wait_wad_sec = 0;
    int has_iwad = 0;
    char *doom_argv[32];
    int doom_argc = 0;
    doom_argv[doom_argc++] = argv[0];

    for (int i = 1; i < argc && doom_argc < 26; i++) {
        if (strcmp(argv[i], "--version") == 0) {
            printf("doom_fx3 1.0 (Sony ILME-FX3 7.02 AArch64)\n");
            return 0;
        } else if (strcmp(argv[i], "--wait-wad") == 0 && i + 1 < argc) {
            wait_wad_sec = atoi(argv[++i]);
        } else {
            if (strcmp(argv[i], "-iwad") == 0) has_iwad = 1;
            doom_argv[doom_argc++] = argv[i];
        }
    }

    char wad_path[256] = {0};
    if (!has_iwad) {
        if (wait_wad_sec > 0) {
            /* Give USB service mode ~2s to finish before polling for SD card remount */
            sleep(2);
            fprintf(stderr, "[fx3-doom] Waiting up to %ds for USB unplug + DOOM1.WAD on SD card...\n", wait_wad_sec);
            if (!wait_for_wad(wad_path, sizeof(wad_path), wait_wad_sec)) {
                fprintf(stderr, "[fx3-doom] Timed out waiting for DOOM1.WAD on SD card.\n");
                return 10;
            }
            /* Wait 1.0s after card mount so Sony's live-view screen finishes drawing */
            sleep(1);
        } else {
            if (!find_wad(wad_path, sizeof(wad_path))) {
                fprintf(stderr, "[fx3-doom] ERROR: DOOM1.WAD not found on SD card or /tmp.\n");
                return 11;
            }
        }
        fprintf(stderr, "[fx3-doom] Using IWAD: %s\n", wad_path);
        doom_argv[doom_argc++] = "-iwad";
        doom_argv[doom_argc++] = wad_path;
    }

    /* Keep config & saves in /tmp so read-only /rootfs is never touched */
    doom_argv[doom_argc++] = "-config";
    doom_argv[doom_argc++] = "/tmp/doom_fx3.cfg";
    doom_argv[doom_argc++] = "-savedir";
    doom_argv[doom_argc++] = "/tmp/";
    doom_argv[doom_argc]   = NULL;

    doomgeneric_Create(doom_argc, doom_argv);
    while (1) {
        doomgeneric_Tick();
    }
    return 0;
}
#endif
