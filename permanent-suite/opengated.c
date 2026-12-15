/* Standalone Sony ILME-FX3 (Ver. 7.02) permanent Open-Gate + 3:2 Playback daemon (/usr/bin/opengated)
 * Launched cleanly in the background from /usr/bin/fserr.sh on every cold boot & hibernation wake.
 * Zero Sony ELF binaries modified on flash (/usr/lib/libIMDB.so stays 100% factory stock).
 *
 * Capabilities:
 *   - Full 3:2 Open Gate recording + hardware-verified avdec32_fx3_v1 3:2 playback (598 sites, 38 guards)
 *   - Safe Movie-mode gate (*sysmode == 3) read directly from im.elf (/proc/<im_pid>/mem)
 *   - Hardware C1 (0x000000a7) 1.5s Photo-mode hold toggle read from im.elf's live InfraInput table
 *   - Red Tally / REC LED blink feedback (0x6a, 0x83, 0x67, 0xd2) via kernel osal_uipc (0x807e002f)
 *   - SD-card / /setting overrides: OPENGATE.OFF > OPENGATE.PB > OPENGATE.ON
 *   - Persistent mode state in /setting/open_gate.dat
 *   - --self-check mode: read-only live verification of all 7 hardware subsystems before hooking fserr.sh
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <time.h>

#ifndef OG_ENABLE_4224
#define OG_ENABLE_4224 1
#endif

#include "../emu/build/fx3_sites.h"
#include "og_scopes.h"
#include "og_usb_ssd.h"
#include "og_doom.h"
#if OG_ENABLE_4224
#include "../ram_experiments/native4224_sites.h"
#endif

enum {
    OG_OK                  = 0,
    OG_ERR_BAD_MODE        = -1,
    OG_ERR_IN_MOVIE        = -2,
    OG_ERR_DLSYM           = -3,
    OG_ERR_MAPS            = -4,
    OG_ERR_DMM_ALLOC       = -5,
    OG_ERR_OPEN            = -6,
    OG_ERR_MMAP            = -7,
    OG_ERR_FOREIGN         = -8,
    OG_ERR_IO              = -9,
    OG_ERR_ROLLBACK_FAILED = -10,
    OG_ERR_PERSIST         = -11,
    OG_ERR_ICACHE          = -12,
    OG_ERR_NO_IM           = -13,
    OG_ERR_DMM_LIVE        = -14,
};

enum {
    OG_MODE_OFF            = 0,
    OG_MODE_OPEN_GATE_4K   = 1, /* 3840x2560 (3.8K 24/25/30p + 3:2 playback) */
    OG_MODE_PLAYBACK_ONLY  = 2, /* Stock 16:9 rec + 3:2 playback */
    OG_MODE_OPEN_GATE_4224 = 3, /* 4224x2816 (4.2K 300M 24/25/30p + 3:2 playback) */
    OG_MODE_SQ60           = 4, /* S&Q 60->24p Full-Frame 3:2 Open Gate (1920x1280 via HD 120fps) + 3:2 playback */
    OG_MODE_COUNT          = 5,
};

#if OG_ENABLE_4224
/* Hardware-proven FX3 7.02 coprocessor DMM layout 0x2a ONLY (leaves HD layout 0x28 @ 0x1f82a00 stock!) */
#define CP_DMM_G_UNITS_PTR        0x013f8b30u
#define CP_DMM_N_OBJ              0x580u      /* 1408 unit objects in cpapp-b.bin DMM pool */
#define CP_DMM_OBJ_SZ             0x50u       /* 80 bytes per unit object (matches cpapp-b.bin) */
#define CP_DMM_KEY_4K_OUT         0x3f1u
#define CP_DMM_SZ_STOCK           0x00ca8000u /* 8 x 13.27 MB */
#define CP_DMM_SZ_4224            0x00e90000u /* Proven Dec 1/3 (C9985-87, C9992): 7 x 15.27 MB */
#define CP_DMM_REC2A_BASE_ADDR    0x01f82a58u /* 4K layout 0x2a first plane record (+0xc = 0x01f82a64) */
#define CP_OUTSZ_GUARD0           0x013c31c0u
#define CP_OUTSZ_4K               0x013c31c8u

static uint8_t g_cp_dmm_pool[CP_DMM_N_OBJ * CP_DMM_OBJ_SZ];
#endif

static void dcache_clean_range(const void *addr, size_t len);

/* Verified Sony FX3 Ver. 7.02 addresses */
#define FX3_APPFW_SYSMODE_OFF     0x08226d90ULL  /* appFw.so native_mode() -> adrp 0x821c000 + 0x538 + 0xa858 */
#define FX3_LIBOBJ_INFRA_PTR_OFF  0x002cde48ULL  /* libObj.so InfraInput::GetInstance() -> adrp 0x2cd000 + 0xe48 */
#define FX3_LIBOBJ_GRM_PTR_OFF    0x002ce528ULL  /* libObj.so GRM screen manager singleton */
#define FX3_OSD_W                 640u
#define FX3_OSD_H                 480u
#define FX3_OSD_PIXELS            (FX3_OSD_W * FX3_OSD_H)
#define FX3_OSD_BYTES             (FX3_OSD_PIXELS * 2u)
#define FX3_SYSMODE_MOVIE         3u
#define FX3_KEY_CUSTOM1           0x00000066u    /* Hardware-captured FX3 physical C1 button (0->1 on live press!) */
#define FX3_KEY_DELETE            0x000001f8u    /* Hardware-verified FX3 physical Trash/Delete button (Movie 1.5s hold -> USB-C SSD!) */
#define OG_USB_SSD_HOLD_MS        1500ULL        /* 1.5s continuous Trash hold in Movie mode arms USB-C 3.0 SSD Slot 2 */
#define FX3_AVCAM_PHYS_BASE       0x401000000ULL
#define FX3_AVCAM_KVA             0xffffffc001000000ULL
#define FX3_AVCAM_SENTINEL_OFF    0x00bf8e70ULL  /* 0x08701000 = stock 16:9, 0x10e01e0a = patched 3:2 */
#define FX3_AVCAM_SENTINEL_STOCK  0x08701000u
#define FX3_VIPT_ALIGN            0x200000ULL
#define FX3_PAGE_SIZE             4096ULL
#define FX3_DMM_BUF_SIZE          0x1000u
#define FX3_DMA_LINE              64u

#define OG_POLL_US                100000u        /* 100 ms poll interval */
#define OG_C1_HOLD_TICKS          15u            /* 1.5 s continuous hold */
#define OG_PERSIST_MAGIC          0x3346474fu    /* 'OGF3' */
#if OG_ENABLE_4224
#define OG_PERSIST_SCHEMA         4u             /* v4: v3.0 (3.8K 24/25/30p default + 4.2K H5/D16/R19 300M via C1) */
#define OG_DEFAULT_BOOT_MODE      OG_MODE_OPEN_GATE_4K
#else
#define OG_PERSIST_SCHEMA         2u             /* v2: classic 3.8K Open Gate <-> Stock 16:9 */
#define OG_DEFAULT_BOOT_MODE      OG_MODE_OPEN_GATE_4K
#endif
#define OG_PERSIST_PATH           "/setting/open_gate.dat"
#define OG_PERSIST_TMP            "/setting/open_gate.dat.tmp"
#define OG_DSQ_MAGIC              0x3144474fu    /* 'OGD1' */
#define OG_DSQ_PATH               "/setting/open_gate_dsq.dat"
#define OG_DSQ_TMP                "/setting/open_gate_dsq.dat.tmp"
#define OG_DSQ_COUNT              7u
#define OG_OVL_MAGIC              0x314f474fu    /* 'OGO1' */
#define OG_OVL_PATH               "/setting/open_gate_ovl.dat"
#define OG_OVL_TMP                "/setting/open_gate_ovl.dat.tmp"
#define OG_OVL_OFF                0u
#define OG_OVL_FALSE_COLOR        1u
#define OG_OVL_SCOPES_WB          2u
#define OG_OVL_WB_SPOT            3u
#define OG_OVL_PARADE_VEC         4u
#define OG_OVL_COUNT              5u
#define OG_OVL_POLL_US            90000u         /* ~10-11 fps while live scopes/FC active in Movie mode */
#define OG_MOVIE_C1_HOLD_TICKS    14u            /* ~0.85s hold in Movie mode cycles all 5 overlay modes */
#define OG_LOCK_PATH              "/tmp_wbshd/opengated.lock"
#define OG_STATUS_PATH            "/tmp_wbshd/opengated_status.txt"
#define OG_SELFCHECK_PATH         "/tmp_wbshd/opengated_selfcheck.txt"

typedef int (*osal_valloc_fn)(uint32_t qid, void **out_msg, uint32_t size, uint32_t flag);
typedef int (*osal_set_src_fn)(void *msg, uint32_t src_qid);
typedef int (*osal_snd_msg_fn)(uint32_t qid, void *msg);
typedef int (*osal_snd_sync_fn)(uint32_t qid, void *msg);
typedef int (*osal_rcv_tmo_fn)(uint32_t qid, void **out_msg, uint32_t tmo_ms);
typedef int (*osal_free_msg_fn)(uint32_t qid, void *msg);
typedef int (*osal_dyn_id_fn)(uint32_t cmd, uint32_t arg1, uintptr_t arg2);

struct og_persist {
    uint32_t magic;
    uint32_t schema;
    uint32_t mode;
    uint32_t inv_mode;
};

struct og_libs {
    void             *h_uipc;
    osal_valloc_fn    osal_valloc;
    osal_set_src_fn   osal_set_src;
    osal_snd_msg_fn   osal_snd_msg;
    osal_snd_sync_fn  osal_snd_sync;
    osal_rcv_tmo_fn   osal_rcv_tmo;
    osal_free_msg_fn  osal_free_msg;
    osal_dyn_id_fn    osal_dyn_id;
};

struct og_im {
    int      pid;
    uint64_t libmpr_base;
    uint64_t appfw_base;
    uint64_t libobj_base;
    uint64_t c1_addrs[8];
    int      c1_count;
    uint64_t del_addrs[8];
    int      del_count;
};

struct og_ctx {
    struct og_libs *libs;
    struct og_im   *im;
    uint64_t        dmm_phys;
    uint32_t        dmm_id;
    int             dmm_held;
    int             fd_mem_sync;
    int             fd_mem;
    int             fd_im_mem;
    void           *dmm_map_base;
    size_t          dmm_map_len;
    uint8_t        *dmm_map;
    uint32_t        cp_cache_line;
    int             cp_cache_valid;
    uint8_t         cp_cache[FX3_DMA_LINE];
};

static uint8_t  g_start_state[FX3_SITE_COUNT];
static uint16_t g_touched[FX3_SITE_COUNT];
static uint32_t g_cur_mode = OG_MODE_OFF;
static uint32_t g_want_mode = OG_DEFAULT_BOOT_MODE;
static int      g_applied_once = 0;
#if OG_ENABLE_4224
static int      g_movie_ran = 0;    /* set whenever Movie mode (sysmode==3) ran since boot/wake */
#endif
static int      g_movie_in_pb = 0;  /* set when Movie mode (sysmode==3) ran while in Stock 16:9 */
static int      g_splash_shown = 0; /* 1 once OPENGATE_BOOT.BMP has displayed on this boot/wake */
static uint32_t g_dsq_idx = 0;      /* 0=1.00x(3:2), 1=1.33x, 2=1.50x, 3=1.60x, 4=1.65x, 5=1.80x, 6=2.00x */
static uint32_t g_ovl_mode = OG_OVL_OFF; /* 0=OFF, 1=EL Zone FC, 2=Scopes+WB, 3=WB Spot, 4=Parade+Vec */
static uint64_t g_ovl_yuv_phys = 0;
static uint32_t g_ovl_yuv_w = 1440u, g_ovl_yuv_h = 1080u;
static og_telemetry_t g_ovl_tel;
static char     g_ovl_diag[96] = "idle";
static char     g_splash_diag[192] = "none";
static int      g_last_rc = 0;
static uint32_t g_toggle_count = 0;
static uint32_t g_apply_count = 0;

static uint64_t read_ctr_el0(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(v));
    return v;
}

static uint32_t load_le32(const uint8_t *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static int file_exists(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static int find_sd_or_setting_file(const char *filename, char *out_path, size_t cap) {
    /* 1. Dynamically scan /proc/mounts for any mounted SD card (vfat/exfat/msdos/fuse/mmc) */
    FILE *mf = fopen("/proc/mounts", "r");
    if (mf) {
        char line[512];
        while (fgets(line, sizeof(line), mf)) {
            char dev[128], mnt[192], fstype[64];
            if (sscanf(line, "%127s %191s %63s", dev, mnt, fstype) == 3) {
                if (strcmp(fstype, "vfat") == 0 || strcmp(fstype, "exfat") == 0 ||
                    strcmp(fstype, "msdos") == 0 || strncmp(fstype, "fuse", 4) == 0 ||
                    strncmp(dev, "/dev/mmc", 8) == 0 || strncmp(mnt, "/image_ms", 9) == 0 ||
                    strncmp(mnt, "/mnt/sd", 7) == 0) {
                    int n = snprintf(out_path, cap, "%s/%s", mnt, filename);
                    if (n > 0 && (size_t)n < cap && file_exists(out_path)) {
                        fclose(mf);
                        return 1;
                    }
                }
            }
        }
        fclose(mf);
    }
    /* 2. Static Sony SD mount fallbacks + /setting fallback */
    static const char *const dirs[] = {
        "/image_msa", "/image_msb", "/mnt/sd0", "/mnt/sd1", "/setting"
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        int n = snprintf(out_path, cap, "%s/%s", dirs[i], filename);
        if (n > 0 && (size_t)n < cap && file_exists(out_path)) return 1;
    }
    return 0;
}

static int check_override(uint32_t *out_mode) {
    char p[256];
    if (find_sd_or_setting_file("OPENGATE.OFF",  p, sizeof(p))) { *out_mode = OG_MODE_OFF; return 1; }
    if (find_sd_or_setting_file("OPENGATE.PB",   p, sizeof(p))) { *out_mode = OG_MODE_PLAYBACK_ONLY; return 1; }
    if (find_sd_or_setting_file("OPENGATE.SQ60", p, sizeof(p))) { *out_mode = OG_MODE_SQ60; return 1; }
    if (find_sd_or_setting_file("OPENGATE.3840", p, sizeof(p)) ||
        find_sd_or_setting_file("OPENGATE.38K",  p, sizeof(p))) { *out_mode = OG_MODE_OPEN_GATE_4K; return 1; }
    if (find_sd_or_setting_file("OPENGATE.4224", p, sizeof(p)) ||
        find_sd_or_setting_file("OPENGATE.42K",  p, sizeof(p))) { *out_mode = OG_MODE_OPEN_GATE_4224; return 1; }
    if (find_sd_or_setting_file("OPENGATE.ON",   p, sizeof(p))) { *out_mode = OG_DEFAULT_BOOT_MODE; return 1; }
    return 0;
}

static void persist_load(uint32_t *out_mode) {
    *out_mode = OG_DEFAULT_BOOT_MODE;
    int fd = open(OG_PERSIST_PATH, O_RDONLY);
    if (fd < 0) return;
    struct og_persist rec;
    ssize_t r = read(fd, &rec, sizeof(rec));
    close(fd);
    if (r == (ssize_t)sizeof(rec) &&
        rec.magic == OG_PERSIST_MAGIC &&
        rec.schema == OG_PERSIST_SCHEMA &&
        rec.inv_mode == ~rec.mode &&
        rec.mode < OG_MODE_COUNT) {
#if !OG_ENABLE_4224
        if (rec.mode == OG_MODE_OPEN_GATE_4224) { *out_mode = OG_MODE_OPEN_GATE_4K; return; }
#endif
        *out_mode = rec.mode;
    }
}

static int persist_save(uint32_t mode) {
    struct og_persist rec;
    rec.magic = OG_PERSIST_MAGIC;
    rec.schema = OG_PERSIST_SCHEMA;
    rec.mode = mode;
    rec.inv_mode = ~mode;

    int fd = open(OG_PERSIST_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return OG_ERR_PERSIST;
    ssize_t w = pwrite(fd, &rec, sizeof(rec), 0);
    int f = fsync(fd);
    close(fd);
    if (w != (ssize_t)sizeof(rec) || f != 0) return OG_ERR_PERSIST;
    return (rename(OG_PERSIST_TMP, OG_PERSIST_PATH) == 0) ? OG_OK : OG_ERR_PERSIST;
}

static int load_sony_libs(struct og_libs *libs) {
    memset(libs, 0, sizeof(*libs));
    libs->h_uipc = dlopen("/usr/lib/libosal_uipc.so", RTLD_NOW | RTLD_GLOBAL);
    if (!libs->h_uipc) return OG_ERR_DLSYM;
    libs->osal_valloc   = (osal_valloc_fn)dlsym(libs->h_uipc, "osal_valloc_msg_wait");
    libs->osal_set_src  = (osal_set_src_fn)dlsym(libs->h_uipc, "osal_set_msg_src");
    libs->osal_snd_msg  = (osal_snd_msg_fn)dlsym(libs->h_uipc, "osal_snd_msg");
    libs->osal_snd_sync = (osal_snd_sync_fn)dlsym(libs->h_uipc, "osal_snd_sync_msg");
    libs->osal_rcv_tmo  = (osal_rcv_tmo_fn)dlsym(libs->h_uipc, "osal_rcv_msg_tmo");
    libs->osal_free_msg = (osal_free_msg_fn)dlsym(libs->h_uipc, "osal_free_msg");
    libs->osal_dyn_id   = (osal_dyn_id_fn)dlsym(libs->h_uipc, "osal_dynamic_id");
    if (!libs->osal_valloc || !libs->osal_set_src || !libs->osal_snd_msg ||
        !libs->osal_snd_sync || !libs->osal_rcv_tmo || !libs->osal_free_msg || !libs->osal_dyn_id) {
        return OG_ERR_DLSYM;
    }
    return OG_OK;
}

/* Exact pure-UIPC implementation of libsencore.so _Z9dmm_allocjPj (0xecd0..0xeed4) */
static uint64_t og_dmm_alloc(struct og_libs *libs, uint32_t size, uint32_t *out_id) {
    uint32_t reply_qid = 0;
    if (libs->osal_dyn_id(42u, 0x3du, (uintptr_t)&reply_qid) != 0) return 0;

    void *msg = NULL;
    if (libs->osal_valloc(0x0061003cu, &msg, 40u, 1u) != 0 || !msg) {
        (void)libs->osal_dyn_id(74u, 0u, (uintptr_t)reply_qid);
        return 0;
    }
    (void)libs->osal_set_src(msg, reply_qid);
    uint8_t *m = (uint8_t *)msg;
    *(uint16_t *)(m + 0x00) = 0x20u;
    *(uint32_t *)(m + 0x04) = 0x192u;
    *(uint32_t *)(m + 0x0c) = 10000u;
    *(uint16_t *)(m + 0x14) = (uint16_t)size;
    *(uint16_t *)(m + 0x16) = 1u;

    if (libs->osal_snd_msg(0x0061003cu, msg) != 0) {
        (void)libs->osal_free_msg(0x0061003cu, msg);
        (void)libs->osal_dyn_id(74u, 0u, (uintptr_t)reply_qid);
        return 0;
    }

    void *rep = NULL;
    uint64_t phys = 0;
    if (libs->osal_rcv_tmo(reply_qid, &rep, 10000u) == 0 && rep) {
        uint8_t *r = (uint8_t *)rep;
        int16_t status = *(int16_t *)(r + 0x02);
        uint32_t got_sz = *(uint32_t *)(r + 0x20);
        if (status == 0 && size <= got_sz) {
            if (out_id) *out_id = *(uint32_t *)(r + 0x0c);
            phys = *(uint64_t *)(r + 0x18);
        }
        (void)libs->osal_free_msg(reply_qid, rep);
    }
    (void)libs->osal_dyn_id(74u, 0u, (uintptr_t)reply_qid);
    return phys;
}

/* Exact pure-UIPC implementation of libsencore.so _Z8dmm_freej (0xeed4..0xf038) */
static void og_dmm_free(struct og_libs *libs, uint32_t id) {
    uint32_t reply_qid = 0;
    if (libs->osal_dyn_id(42u, 0x3du, (uintptr_t)&reply_qid) != 0) return;

    void *msg = NULL;
    if (libs->osal_valloc(0x0061003cu, &msg, 40u, 1u) != 0 || !msg) {
        (void)libs->osal_dyn_id(74u, 0u, (uintptr_t)reply_qid);
        return;
    }
    (void)libs->osal_set_src(msg, reply_qid);
    uint8_t *m = (uint8_t *)msg;
    *(uint16_t *)(m + 0x00) = 0x23u;
    *(uint32_t *)(m + 0x08) = id;
    *(uint16_t *)(m + 0x16) = 2u;

    if (libs->osal_snd_msg(0x0061003cu, msg) != 0) {
        (void)libs->osal_free_msg(0x0061003cu, msg);
        (void)libs->osal_dyn_id(74u, 0u, (uintptr_t)reply_qid);
        return;
    }
    void *rep = NULL;
    if (libs->osal_rcv_tmo(reply_qid, &rep, 10000u) == 0 && rep) {
        (void)libs->osal_free_msg(reply_qid, rep);
    }
    (void)libs->osal_dyn_id(74u, 0u, (uintptr_t)reply_qid);
}

/* Exact pure-UIPC implementation of libsencore.so _Z20sen_control_cache_cpimj (0x13a30) */
static int og_sen_control_cache_cp(struct og_libs *libs, uint32_t dir, uint64_t cp_addr, uint32_t size) {
    void *msg = NULL;
    if (libs->osal_valloc(0x928a0770u, &msg, 0x150u, 1u) != 0 || !msg) return -1;
    uint8_t *m = (uint8_t *)msg;
    *(uint64_t *)(m + 0x18) = cp_addr;
    *(uint32_t *)(m + 0x20) = size;
    *(uint16_t *)(m + 0x26) = (dir != 0u) ? 1u : 0u;
    int rc = libs->osal_snd_sync(0x928a0770u, msg);
    int ok = (rc == 0 && m[1] == 1u);
    (void)libs->osal_free_msg(0x928a0770u, msg);
    return ok ? 0 : -1;
}

/* Exact pure-UIPC implementation of libsencore.so _Z18sen_control_dmm_cpiiPmj (0x13b14) */
static int og_sen_control_dmm_cp(struct og_libs *libs, uint32_t dir, uint8_t mode, uint64_t *addr, uint32_t size) {
    void *msg = NULL;
    if (libs->osal_valloc(0x928a0770u, &msg, 0x150u, 1u) != 0 || !msg) return -1;
    uint8_t *m = (uint8_t *)msg;
    m[0] = mode;
    *(uint64_t *)(m + 0x18) = *addr;
    *(uint32_t *)(m + 0x20) = size;
    *(uint16_t *)(m + 0x26) = (dir == 0u) ? 0x10u : 0x11u;
    int rc = libs->osal_snd_sync(0x928a0770u, msg);
    int ok = (rc == 0 && m[1] == 1u);
    if (ok && mode == 1u) {
        *addr = *(uint64_t *)(m + 0x10);
    }
    (void)libs->osal_free_msg(0x928a0770u, msg);
    return ok ? 0 : -1;
}

/* Exact implementation of libsencore.so sen_dma_transfer (0x13c24..0x13e5c) using /dev/pcidma */
static uint32_t og_sen_dma_transfer(struct og_libs *libs, uint32_t dir, uint64_t src, uint64_t dst, uint32_t size) {
    uint64_t cp_addr = (dir == 0u) ? src : dst;
    if (og_sen_control_cache_cp(libs, dir, cp_addr, size) != 0) return 1u;

    uint64_t mapped = cp_addr;
    int need_dmm_cp = (cp_addr >= 0xf0000000ULL && cp_addr <= 0xffffffffULL);
    if (need_dmm_cp) {
        if (og_sen_control_dmm_cp(libs, dir, 1u, &mapped, size) != 0) return 2u;
        if (dir == 0u) src = mapped;
        else           dst = mapped;
    }

    int fd = open("/dev/pcidma", O_RDWR);
    if (fd < 0) return 3u;

    struct {
        uint8_t  b0;
        uint8_t  b1;
        uint8_t  dir;
        uint8_t  b3;
        uint32_t size;
        uint64_t src;
        uint64_t dst;
    } req;
    memset(&req, 0, sizeof(req));
    req.b0   = 0u;
    req.b1   = 5u;
    req.dir  = (uint8_t)dir;
    req.size = size;
    req.src  = src;
    req.dst  = dst;

    int rc = ioctl(fd, 0x40185001UL, &req);
    close(fd);
    if (rc != 0) return 4u;

    if (cp_addr > 0xefffffffULL) {
        if (og_sen_control_dmm_cp(libs, dir, 8u, &mapped, size) != 0) return 5u;
    }
    return 0u;
}

/* Fast read-only Bank-8 / CP-RAM DMA read:
 *   - Flushes CP-B ARM CPU cache for CP-B CPU RAM + SSYC descriptor pools (< 0x12000000, read only on discovery).
 *   - Bank-8 hardware ISP video buffers (>= 0x12000000) are uncached DMA DRAM — skipping
 *     og_sen_control_cache_cp eliminates 1,500 UIPC RPCs/s into CP-B 0x928a0770 during REC! */
static uint32_t og_sen_dma_read_fd(struct og_libs *libs, int fd_pcidma,
                                   uint32_t cp_addr, uint64_t dst_phys, uint32_t size) {
    if (fd_pcidma < 0) return 3u;
    if (cp_addr < 0x12000000u) {
        if (og_sen_control_cache_cp(libs, 0u, (uint64_t)cp_addr, size) != 0) return 1u;
    }
    struct {
        uint8_t  b0;
        uint8_t  b1;
        uint8_t  dir;
        uint8_t  b3;
        uint32_t size;
        uint64_t src;
        uint64_t dst;
    } req;
    memset(&req, 0, sizeof(req));
    req.b0   = 0u;
    req.b1   = 5u;
    req.dir  = 0u;
    req.size = size;
    req.src  = (uint64_t)cp_addr;
    req.dst  = dst_phys;
    return (ioctl(fd_pcidma, 0x40185001UL, &req) == 0) ? 0u : 4u;
}

/* Direct UIPC indicator send — exact match to libObj.so CIFInfraIndctr::SetState (0xc3e78 -> 0xc3cd4) */
static int indctr_set_led(struct og_libs *libs, uint32_t led_id, int on) {
    if (!libs->osal_valloc || !libs->osal_set_src || !libs->osal_snd_msg) return -1;
    void *msg = NULL;
    int rc = libs->osal_valloc(0x807e002fU, &msg, 36, 1);
    if (rc != 0 || !msg) return -2;
    libs->osal_set_src(msg, 0x807e0030U);
    uint32_t *m = (uint32_t *)msg;
    memset(m, 0, 36);
    m[0] = 1u;                 /* SetState cmd */
    m[1] = led_id;             /* 0x6a, 0x83, 0x67, 0xd2 */
    m[2] = 0u;
    m[3] = on ? 1u : 0u;       /* TState.on */
    m[4] = 0xffffffffu;        /* TState.ptn = -1 (wildcard, required by indctr.ko!) */
    m[5] = 0xffffffffu;        /* TState.kind = -1 (wildcard, required by indctr.ko!) */
    rc = libs->osal_snd_msg(0x807e002fU, msg);
    if (rc != 0 && libs->osal_free_msg) {
        libs->osal_free_msg(0x807e002fU, msg);
    }
    return rc;
}

static void tally_blink(struct og_libs *libs, uint32_t count, uint32_t on_ms, uint32_t off_ms) {
    static const uint32_t leds[4] = { 0x6a, 0x83, 0x67, 0xd2 };
    for (uint32_t k = 0; k < count; k++) {
        for (int i = 0; i < 4; i++) (void)indctr_set_led(libs, leds[i], 1);
        usleep(on_ms * 1000u);
        for (int i = 0; i < 4; i++) (void)indctr_set_led(libs, leds[i], 0);
        if (k + 1u < count) usleep(off_ms * 1000u);
    }
}

static int find_im_pid(void) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        char path[64], comm[64];
        snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, comm, sizeof(comm) - 1);
        close(fd);
        if (n > 0) {
            comm[n] = '\0';
            if (strncmp(comm, "im.elf", 6) == 0 && (comm[6] == '\n' || comm[6] == '\0')) {
                found = atoi(de->d_name);
                break;
            }
        }
    }
    closedir(d);
    return found;
}

static int find_im_maps(struct og_im *im) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/maps", im->pid);
    FILE *fp = fopen(path, "r");
    if (!fp) return OG_ERR_MAPS;

    im->libmpr_base = 0;
    im->appfw_base  = 0;
    im->libobj_base = 0;
    char line[512];
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (!strstr(line, " 00000000 ")) continue;
        unsigned long long start = 0;
        if (sscanf(line, "%llx-", &start) != 1) continue;
        if (!im->libmpr_base && strstr(line, "libmpr.so")) im->libmpr_base = (uint64_t)start;
        if (!im->appfw_base  && strstr(line, "appFw.so"))  im->appfw_base  = (uint64_t)start;
        if (!im->libobj_base && strstr(line, "libObj.so")) im->libobj_base = (uint64_t)start;
        if (im->libmpr_base && im->appfw_base && im->libobj_base) break;
    }
    fclose(fp);
    return (im->libmpr_base && im->appfw_base && im->libobj_base) ? OG_OK : OG_ERR_MAPS;
}

static int im_read_u32(int fd_mem, uint64_t addr, uint32_t *out) {
    return (pread(fd_mem, out, 4, (off_t)addr) == 4) ? 0 : -1;
}

static int im_read_u64(int fd_mem, uint64_t addr, uint64_t *out) {
    return (pread(fd_mem, out, 8, (off_t)addr) == 8) ? 0 : -1;
}

/* Locate live C1 (0x000000a7) event-value address(es) inside im.elf's InfraInput subscriber list.
 * Verified in libObj.so 0xc8bb4 (g_InfraInput = +0x2cde48), 0xc9508 (head = [infra+0xf0]),
 * 0xc90e8..0xc9118 (count = [node+0x40], arr = [node+0x48], stride 0x50, key = [e+0x04], val = [e+0x14]).
 */
static int find_c1_addrs(int fd_mem, struct og_im *im) {
    im->c1_count = 0;
    im->del_count = 0;
    uint64_t infra = 0;
    if (im_read_u64(fd_mem, im->libobj_base + FX3_LIBOBJ_INFRA_PTR_OFF, &infra) != 0 || infra < 0x10000ULL) {
        return 0;
    }
    uint64_t node = 0;
    if (im_read_u64(fd_mem, infra + 0xf0ULL, &node) != 0) return 0;

    for (int hop = 0; hop < 64 && node >= 0x10000ULL; hop++) {
        uint32_t cnt = 0;
        uint64_t arr = 0, next = 0;
        if (im_read_u64(fd_mem, node + 0x00ULL, &next) != 0) break;
        if (im_read_u32(fd_mem, node + 0x40ULL, &cnt)  != 0) break;
        if (im_read_u64(fd_mem, node + 0x48ULL, &arr)  != 0) break;
        if (cnt > 0 && cnt <= 4096 && arr >= 0x10000ULL) {
            /* Bulk-read key table entries in 32-entry (2560 B) chunks for speed */
            uint8_t chunk[32 * 0x50];
            uint32_t i = 0;
            while (i < cnt) {
                uint32_t take = cnt - i;
                if (take > 32) take = 32;
                ssize_t got = pread(fd_mem, chunk, take * 0x50u, (off_t)(arr + (uint64_t)i * 0x50ULL));
                if (got != (ssize_t)(take * 0x50u)) break;
                for (uint32_t j = 0; j < take; j++) {
                    uint32_t kc = load_le32(chunk + j * 0x50u + 0x04u);
                    if (kc == FX3_KEY_CUSTOM1 && im->c1_count < 8) {
                        im->c1_addrs[im->c1_count++] = arr + (uint64_t)(i + j) * 0x50ULL + 0x14ULL;
                    } else if (kc == FX3_KEY_DELETE && im->del_count < 8) {
                        im->del_addrs[im->del_count++] = arr + (uint64_t)(i + j) * 0x50ULL + 0x14ULL;
                    }
                }
                i += take;
            }
        }
        node = next;
    }
    return im->c1_count;
}

static int read_c1_pressed(int fd_mem, struct og_im *im) {
    if (im->c1_count == 0) {
        find_c1_addrs(fd_mem, im);
    }
    for (int i = 0; i < im->c1_count; i++) {
        uint32_t v = 0;
        if (im_read_u32(fd_mem, im->c1_addrs[i], &v) == 0 && (v == 1u || v == 2u)) {
            return 1;
        }
    }
    return 0;
}

static int read_del_pressed(int fd_mem, struct og_im *im) {
    if (im->del_count == 0) {
        find_c1_addrs(fd_mem, im);
    }
    for (int i = 0; i < im->del_count; i++) {
        uint32_t v = 0;
        if (im_read_u32(fd_mem, im->del_addrs[i], &v) == 0 && (v == 1u || v == 2u)) {
            return 1;
        }
    }
    return 0;
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int ctx_open(struct og_ctx *ctx, struct og_libs *libs, struct og_im *im) {
    memset(ctx, 0, sizeof(*ctx));
    ctx->libs = libs;
    ctx->im = im;
    ctx->fd_mem_sync = -1;
    ctx->fd_mem = -1;
    ctx->fd_im_mem = -1;

    ctx->dmm_phys = og_dmm_alloc(libs, FX3_DMM_BUF_SIZE, &ctx->dmm_id);
    if (ctx->dmm_phys < 0x400000000ULL || ctx->dmm_phys >= 0x500000000ULL) {
        return OG_ERR_DMM_ALLOC;
    }
    ctx->dmm_held = 1;

    ctx->fd_mem_sync = open("/dev/mem", O_RDWR | O_SYNC);
    if (ctx->fd_mem_sync < 0) return OG_ERR_OPEN;
    uint64_t pbase = ctx->dmm_phys & ~0xFFFULL;
    uint64_t poff  = ctx->dmm_phys - pbase;
    ctx->dmm_map_len = (size_t)((poff + FX3_DMM_BUF_SIZE + 0xFFFULL) & ~0xFFFULL);
    void *m = mmap(NULL, ctx->dmm_map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                   ctx->fd_mem_sync, (off_t)pbase);
    if (m == MAP_FAILED) return OG_ERR_MMAP;
    ctx->dmm_map_base = m;
    ctx->dmm_map = (uint8_t *)m + poff;

    ctx->fd_mem = open("/dev/mem", O_RDWR);
    if (ctx->fd_mem < 0) return OG_ERR_OPEN;

    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/mem", im->pid);
    ctx->fd_im_mem = open(p, O_RDWR);
    if (ctx->fd_im_mem < 0) return OG_ERR_OPEN;
    return OG_OK;
}

static void ctx_close(struct og_ctx *ctx) {
    if (ctx->fd_im_mem >= 0) close(ctx->fd_im_mem);
    if (ctx->fd_mem >= 0) close(ctx->fd_mem);
    if (ctx->dmm_map_base) {
        munmap(ctx->dmm_map_base, ctx->dmm_map_len);
        ctx->dmm_map_base = NULL;
        ctx->dmm_map = NULL;
        ctx->dmm_map_len = 0;
    }
    if (ctx->fd_mem_sync >= 0) close(ctx->fd_mem_sync);
    if (ctx->dmm_held && ctx->libs && ctx->libs->osal_dyn_id) {
        og_dmm_free(ctx->libs, ctx->dmm_id);
    }
    ctx->dmm_held = 0;
}

static int cp_read(struct og_ctx *ctx, uint32_t cp_addr, uint8_t *out, uint32_t len) {
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur = cp_addr + done;
        uint32_t line = cur & ~(FX3_DMA_LINE - 1u);
        uint32_t loff = cur - line;
        uint32_t chunk = FX3_DMA_LINE - loff;
        if (chunk > len - done) chunk = len - done;
        if (!ctx->cp_cache_valid || ctx->cp_cache_line != line) {
            if (og_sen_dma_transfer(ctx->libs, 0, (uint64_t)line, ctx->dmm_phys, FX3_DMA_LINE) != 0) {
                ctx->cp_cache_valid = 0;
                return OG_ERR_IO;
            }
            memcpy(ctx->cp_cache, ctx->dmm_map, FX3_DMA_LINE);
            ctx->cp_cache_line = line;
            ctx->cp_cache_valid = 1;
        }
        memcpy(out + done, ctx->cp_cache + loff, chunk);
        done += chunk;
    }
    return OG_OK;
}

static int cp_write(struct og_ctx *ctx, uint32_t cp_addr, const uint8_t *data, uint32_t len) {
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur = cp_addr + done;
        uint32_t line = cur & ~(FX3_DMA_LINE - 1u);
        uint32_t loff = cur - line;
        uint32_t chunk = FX3_DMA_LINE - loff;
        if (chunk > len - done) chunk = len - done;
        if (og_sen_dma_transfer(ctx->libs, 0, (uint64_t)line, ctx->dmm_phys, FX3_DMA_LINE) != 0) {
            ctx->cp_cache_valid = 0;
            return OG_ERR_IO;
        }
        memcpy(ctx->dmm_map + loff, data + done, chunk);
        if (og_sen_dma_transfer(ctx->libs, 1, ctx->dmm_phys, (uint64_t)line, FX3_DMA_LINE) != 0) {
            ctx->cp_cache_valid = 0;
            return OG_ERR_IO;
        }
        ctx->cp_cache_valid = 0;
        done += chunk;
    }
    return OG_OK;
}

static int avcam_code_write_verify(struct og_ctx *ctx, uint32_t file_off, const uint8_t *data, uint32_t len) {
    if (len != 4u || (file_off & 3u) != 0u) return OG_ERR_IO;
    uint32_t l1ip = (uint32_t)(read_ctr_el0() >> 14) & 3u;
    if (l1ip < 2u) return OG_ERR_ICACHE;

    uint64_t page = (uint64_t)file_off & ~(FX3_PAGE_SIZE - 1ULL);
    uint64_t poff = (uint64_t)file_off - page;
    void *res = mmap(NULL, FX3_VIPT_ALIGN + FX3_PAGE_SIZE, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (res == MAP_FAILED) return OG_ERR_MMAP;

    uint64_t want = (FX3_AVCAM_KVA + page) & (FX3_VIPT_ALIGN - 1ULL);
    uint64_t va = (uint64_t)(uintptr_t)res + ((want - (uint64_t)(uintptr_t)res) & (FX3_VIPT_ALIGN - 1ULL));
    void *m = mmap((void *)(uintptr_t)va, FX3_PAGE_SIZE, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_FIXED, ctx->fd_mem, (off_t)(FX3_AVCAM_PHYS_BASE + page));
    if (m == MAP_FAILED || (uint64_t)(uintptr_t)m != va) {
        munmap(res, FX3_VIPT_ALIGN + FX3_PAGE_SIZE);
        return OG_ERR_MMAP;
    }

    volatile uint32_t *slot = (volatile uint32_t *)((uintptr_t)m + (uintptr_t)poff);
    uint32_t word = load_le32(data);
    *slot = word;
    uint64_t addr_va = (uint64_t)(uintptr_t)slot;
    __asm__ volatile(
        "dc cvau, %0\n"
        "dsb ish\n"
        "ic ivau, %0\n"
        "dsb ish\n"
        "isb\n"
        :: "r"(addr_va) : "memory"
    );
    uint32_t rb = *slot;
    munmap(res, FX3_VIPT_ALIGN + FX3_PAGE_SIZE);
    if (rb != word) return OG_ERR_IO;

    uint8_t kv[4];
    ssize_t r = pread(ctx->fd_mem, kv, 4, (off_t)(FX3_AVCAM_PHYS_BASE + file_off));
    if (r != 4 || memcmp(kv, data, 4) != 0) return OG_ERR_IO;
    return OG_OK;
}

static int dom_read(struct og_ctx *ctx, uint8_t dom, uint32_t addr, uint8_t *out, uint32_t len) {
    if (dom == DOM_CP || dom == DOM_CP_STORED) {
        return cp_read(ctx, addr, out, len);
    } else if (dom == DOM_AVCAM || dom == DOM_AVCAM_CODE) {
        ssize_t r = pread(ctx->fd_mem, out, len, (off_t)(FX3_AVCAM_PHYS_BASE + addr));
        return (r == (ssize_t)len) ? OG_OK : OG_ERR_IO;
    } else if (dom == DOM_LIBMPR) {
        ssize_t r = pread(ctx->fd_im_mem, out, len, (off_t)(ctx->im->libmpr_base + addr));
        return (r == (ssize_t)len) ? OG_OK : OG_ERR_IO;
    }
    return OG_ERR_IO;
}

static int dom_write_verify(struct og_ctx *ctx, uint8_t dom, uint32_t addr, const uint8_t *data, uint32_t len) {
    if (dom == DOM_AVCAM_CODE) {
        return avcam_code_write_verify(ctx, addr, data, len);
    }
    int rc;
    if (dom == DOM_CP || dom == DOM_CP_STORED) {
        rc = cp_write(ctx, addr, data, len);
    } else if (dom == DOM_AVCAM) {
        uint64_t start = FX3_AVCAM_PHYS_BASE + (uint64_t)addr;
        uint64_t page = start & ~(FX3_PAGE_SIZE - 1ULL);
        uint64_t end_p = (start + (uint64_t)len + FX3_PAGE_SIZE - 1ULL) & ~(FX3_PAGE_SIZE - 1ULL);
        uint64_t map_len = end_p - page;
        void *m = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, ctx->fd_mem, (off_t)page);
        if (m == MAP_FAILED) return OG_ERR_MMAP;
        memcpy((uint8_t *)m + (start - page), data, len);
        dcache_clean_range((uint8_t *)m + (start - page), len);
        munmap(m, map_len);
        rc = OG_OK;
    } else if (dom == DOM_LIBMPR) {
        ssize_t w = pwrite(ctx->fd_im_mem, data, len, (off_t)(ctx->im->libmpr_base + addr));
        rc = (w == (ssize_t)len) ? OG_OK : OG_ERR_IO;
    } else {
        return OG_ERR_IO;
    }
    if (rc != OG_OK) return rc;

    uint8_t check[64];
    rc = dom_read(ctx, dom, addr, check, len);
    if (rc != OG_OK) return rc;
    return (memcmp(check, data, len) == 0) ? OG_OK : OG_ERR_IO;
}

#if OG_ENABLE_4224
static void og_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu); p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu); p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Bulk 4 KB DMA read from coprocessor RAM (128 KB pool in 32 transfers, ~3 ms) */
static int cp_read_bulk(struct og_ctx *ctx, uint32_t cp_addr, uint8_t *out, uint32_t len) {
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur   = cp_addr + done;
        uint32_t base  = cur & ~(FX3_DMA_LINE - 1u);
        uint32_t off   = cur - base;
        uint32_t chunk = len - done;
        uint32_t max_c = FX3_DMM_BUF_SIZE - off;
        if (chunk > max_c) chunk = max_c;
        uint32_t xfer  = (off + chunk + FX3_DMA_LINE - 1u) & ~(FX3_DMA_LINE - 1u);
        if (og_sen_dma_transfer(ctx->libs, 0, (uint64_t)base, ctx->dmm_phys, xfer) != 0) {
            ctx->cp_cache_valid = 0;
            return OG_ERR_IO;
        }
        memcpy(out + done, ctx->dmm_map + off, chunk);
        done += chunk;
    }
    return OG_OK;
}

/* Inspect coprocessor DMM layout 0x2a ONLY (hardware-proven C9992: HD layout 0x28 stays untouched!) */
static int cp_dmm_check_layout2a(struct og_ctx *ctx, int scan_pool, int *out_live_3f1, int *out_state_2a, uint32_t *out_child2a) {
    uint8_t b4[4], recs[9 * 20];
    int live_3f1 = 0;
    if (scan_pool) {
        if (cp_read(ctx, CP_DMM_G_UNITS_PTR, b4, 4) != OG_OK) return OG_ERR_IO;
        uint32_t units = load_le32(b4);
        if (units < 0x00108000u || units >= 0x10000000u || (units & 3u) != 0u) return OG_ERR_FOREIGN;
        memset(g_cp_dmm_pool, 0, sizeof(g_cp_dmm_pool));
        if (cp_read_bulk(ctx, units, g_cp_dmm_pool, sizeof(g_cp_dmm_pool)) != OG_OK) return OG_ERR_IO;

        for (uint32_t i = 0; i < CP_DMM_N_OBJ; i++) {
            const uint8_t *o = g_cp_dmm_pool + i * CP_DMM_OBJ_SZ;
            uint32_t key = load_le32(o + 0x24);
            uint32_t sz  = load_le32(o + 0x14);
            uint32_t par = load_le32(o + 0x20);
            if (key == CP_DMM_KEY_4K_OUT && sz != 0u) {
                int live = 1;
                if (par >= units && par < units + sizeof(g_cp_dmm_pool) && ((par - units) % CP_DMM_OBJ_SZ) == 0u) {
                    live = (g_cp_dmm_pool[(par - units) + 2] & 1u) ? 1 : 0;
                }
                if (live) live_3f1++;
            }
        }
    }

    if (cp_read(ctx, CP_DMM_REC2A_BASE_ADDR, recs, sizeof(recs)) != OG_OK) return OG_ERR_IO;

    int all_stk = 1, all_new = 1;
    for (uint32_t i = 0; i < 8u; i++) {
        const uint8_t *r = recs + i * 20u;
        if (load_le32(r + 4) != 7u || load_le32(r + 8) != CP_DMM_KEY_4K_OUT || load_le32(r + 12) != CP_DMM_SZ_STOCK) all_stk = 0;
        if (i < 7u && (load_le32(r + 4) != 7u || load_le32(r + 8) != CP_DMM_KEY_4K_OUT || load_le32(r + 12) != CP_DMM_SZ_4224)) all_new = 0;
    }
    const uint8_t *r7 = recs + 7u * 20u;
    const uint8_t *r8 = recs + 8u * 20u;
    if (load_le32(r8 + 4) != 4u || load_le32(r8 + 8) != 0xffffffffu) all_stk = 0;
    if (load_le32(r7 + 4) != 4u || load_le32(r7 + 8) != 0xffffffffu || load_le32(r7 + 12) != 0xffffffffu) all_new = 0;

    int state_2a = all_stk ? 0 : (all_new ? 1 : -1);
    if (out_live_3f1) *out_live_3f1 = live_3f1;
    if (out_state_2a) *out_state_2a = state_2a;
    if (out_child2a)  *out_child2a  = CP_DMM_REC2A_BASE_ADDR;
    return OG_OK;
}

static int cp_dmm_set_layout2a(struct og_ctx *ctx, int want_4224, int state_2a, uint32_t child2a) {
    if (state_2a == want_4224) return OG_OK;
    uint8_t sz_b[4];
    og_wr32(sz_b, want_4224 ? CP_DMM_SZ_4224 : CP_DMM_SZ_STOCK);
    for (uint32_t i = 0; i < 7u; i++) {
        int rc = dom_write_verify(ctx, DOM_CP, child2a + i * 20u + 12u, sz_b, 4);
        if (rc != OG_OK) return rc;
    }
    uint8_t rec7[12];
    if (want_4224) {
        og_wr32(rec7 + 0, 4u); og_wr32(rec7 + 4, 0xffffffffu); og_wr32(rec7 + 8, 0xffffffffu);
    } else {
        og_wr32(rec7 + 0, 7u); og_wr32(rec7 + 4, CP_DMM_KEY_4K_OUT); og_wr32(rec7 + 8, CP_DMM_SZ_STOCK);
    }
    return dom_write_verify(ctx, DOM_CP, child2a + 7u * 20u + 4u, rec7, 12);
}

static uint8_t n4224_map_dom(uint8_t d) {
    if (d == N4224_DOM_CP)     return DOM_CP;
    if (d == N4224_DOM_AVCAM)  return DOM_AVCAM;
    return DOM_LIBMPR;
}

/* Normalize any active 4224x2816 v3 delta sites (H5 + R19) back to og2560 (or stock where og==stk)
 * so FX3_SITES preflight sees 100% known bytes even after warm wake from 4.2K mode! */
static int n4224_normalize_to_og2560(struct og_ctx *ctx) {
    static const uint8_t G0[8]     = { 0x00,0x0f,0x70,0x08, 0x3e,0x04,0x00,0x00 };
    static const uint8_t G1[4]     = { 0xd9,0x02,0x00,0x00 };
    static const uint8_t O_OG[4]   = { 0x00,0x0f,0x00,0x0a }; /* 3840x2560 */
    static const uint8_t O_4224[4] = { 0x80,0x10,0x00,0x0b }; /* 4224x2816 */
    uint8_t outsz[16];
    int rc = dom_read(ctx, DOM_CP, CP_OUTSZ_GUARD0, outsz, 16);
    if (rc != OG_OK) return rc;
    if (memcmp(outsz, G0, 8) != 0 || memcmp(outsz + 12, G1, 4) != 0) return OG_ERR_FOREIGN;
    if (memcmp(outsz + 8, O_4224, 4) == 0) {
        rc = dom_write_verify(ctx, DOM_CP, CP_OUTSZ_4K, O_OG, 4);
        if (rc != OG_OK) return rc;
    }

    uint8_t cur[32];
    for (uint32_t i = 0; i < N4224_SITE_COUNT; i++) {
        const struct n4224_site *s = &N4224_SITES[i];
        uint8_t dom = n4224_map_dom(s->dom);
        rc = dom_read(ctx, dom, s->addr, cur, s->len);
        if (rc != OG_OK) return rc;
        const uint8_t *b_stk = N4224_BLOB + s->stk_off;
        const uint8_t *b_og  = N4224_BLOB + s->og_off;
        const uint8_t *b_new = N4224_BLOB + s->new_off;
        if (memcmp(cur, b_og, s->len) == 0 || memcmp(cur, b_stk, s->len) == 0) continue;
        if (memcmp(cur, b_new, s->len) == 0) {
            rc = dom_write_verify(ctx, dom, s->addr, b_og, s->len);
            if (rc != OG_OK) return rc;
        } else {
            return OG_ERR_FOREIGN;
        }
    }
    return OG_OK;
}

static int n4224_apply_overlay(struct og_ctx *ctx) {
    static const uint8_t O_4224[4] = { 0x80,0x10,0x00,0x0b }; /* 4224x2816 */
    int rc = dom_write_verify(ctx, DOM_CP, CP_OUTSZ_4K, O_4224, 4);
    if (rc != OG_OK) return rc;

    uint8_t cur[32];
    for (uint32_t i = 0; i < N4224_SITE_COUNT; i++) {
        const struct n4224_site *s = &N4224_SITES[i];
        uint8_t dom = n4224_map_dom(s->dom);
        rc = dom_read(ctx, dom, s->addr, cur, s->len);
        if (rc != OG_OK) return rc;
        const uint8_t *b_new = N4224_BLOB + s->new_off;
        if (memcmp(cur, b_new, s->len) == 0) continue;
        rc = dom_write_verify(ctx, dom, s->addr, b_new, s->len);
        if (rc != OG_OK) return rc;
    }
    return OG_OK;
}
#endif /* OG_ENABLE_4224 */

static uint8_t want_site_on(uint32_t target_mode, uint8_t grp) {
    if (target_mode == OG_MODE_OPEN_GATE_4K || target_mode == OG_MODE_OPEN_GATE_4224)
        return (grp == GRP_REC || grp == GRP_PB) ? 1u : 0u;
    if (target_mode == OG_MODE_SQ60)
        return (grp == GRP_SQ60 || grp == GRP_PB) ? 1u : 0u;
    if (target_mode == OG_MODE_PLAYBACK_ONLY)
        return (grp == GRP_PB) ? 1u : 0u;
    return 0u;
}

static int reconcile(struct og_libs *libs, struct og_im *im, uint32_t target_mode) {
    if (target_mode >= OG_MODE_COUNT) return OG_ERR_BAD_MODE;

    struct og_ctx ctx;
    int rc = ctx_open(&ctx, libs, im);
    if (rc != OG_OK) { ctx_close(&ctx); return rc; }

    /* Safety gate 1: read im.elf appFw.so *sysmode directly. Refuse in Movie mode (3). */
    uint32_t sysmode = FX3_SYSMODE_MOVIE;
    if (im_read_u32(ctx.fd_im_mem, im->appfw_base + FX3_APPFW_SYSMODE_OFF, &sysmode) != 0 ||
        sysmode == FX3_SYSMODE_MOVIE) {
        ctx_close(&ctx);
        return OG_ERR_IN_MOVIE;
    }

#if OG_ENABLE_4224
    /* Safety gate 2: check coprocessor DMM layout 0x2a BEFORE touching a single byte!
     * Only run the 128 KB live-unit pool scan if Movie mode has actually run since boot/wake. */
    int live_3f1 = 0, state_2a = -1;
    uint32_t child2a = 0;
    int want_4224 = (target_mode == OG_MODE_OPEN_GATE_4224) ? 1 : 0;
    rc = cp_dmm_check_layout2a(&ctx, g_movie_ran, &live_3f1, &state_2a, &child2a);
    if (rc != OG_OK) { ctx_close(&ctx); return rc; }
    if (state_2a < 0) { ctx_close(&ctx); return OG_ERR_FOREIGN; }
    if (state_2a != want_4224 && live_3f1 > 0) {
        ctx_close(&ctx);
        return OG_ERR_DMM_LIVE;
    }

    /* Normalize any surviving 4224 delta sites (e.g., warm wake or switching 4.2K -> 3.8K/16:9) */
    rc = n4224_normalize_to_og2560(&ctx);
    if (rc != OG_OK) { ctx_close(&ctx); return rc; }
#endif

    uint8_t cur[64];
    for (uint32_t i = 0; i < FX3_GUARD_COUNT; i++) {
        const struct fx3_guard *g = &FX3_GUARDS[i];
        rc = dom_read(&ctx, g->dom, g->addr, cur, g->len);
        if (rc != OG_OK) { ctx_close(&ctx); return rc; }
        if (memcmp(cur, FX3_POOL + g->off, g->len) != 0) {
            ctx_close(&ctx);
            return OG_ERR_FOREIGN;
        }
    }

    for (uint32_t i = 0; i < FX3_SITE_COUNT; i++) {
        const struct fx3_site *s = &FX3_SITES[i];
        rc = dom_read(&ctx, s->dom, s->addr, cur, s->len);
        if (rc != OG_OK) { ctx_close(&ctx); return rc; }
        if (memcmp(cur, FX3_POOL + s->old_off, s->len) == 0) {
            g_start_state[i] = 0;
        } else if (memcmp(cur, FX3_POOL + s->new_off, s->len) == 0) {
            g_start_state[i] = 1;
        } else {
            ctx_close(&ctx);
            return OG_ERR_FOREIGN;
        }
    }

    uint32_t n_touched = 0;
    for (uint32_t i = 0; i < FX3_SITE_COUNT; i++) {
        const struct fx3_site *s = &FX3_SITES[i];
        uint8_t want = want_site_on(target_mode, s->grp);
        if (g_start_state[i] == want) continue;
        const uint8_t *bytes = FX3_POOL + (want ? s->new_off : s->old_off);
        rc = dom_write_verify(&ctx, s->dom, s->addr, bytes, s->len);
        if (rc != OG_OK) {
            for (int32_t k = (int32_t)n_touched - 1; k >= 0; k--) {
                uint16_t idx = g_touched[k];
                const struct fx3_site *rs = &FX3_SITES[idx];
                const uint8_t *rb = FX3_POOL + (g_start_state[idx] ? rs->new_off : rs->old_off);
                if (dom_write_verify(&ctx, rs->dom, rs->addr, rb, rs->len) != OG_OK) {
                    ctx_close(&ctx);
                    return OG_ERR_ROLLBACK_FAILED;
                }
            }
            ctx_close(&ctx);
            return rc;
        }
        g_touched[n_touched++] = (uint16_t)i;
    }

#if OG_ENABLE_4224
    /* Update coprocessor DMM layout 0x2a (8x13.27MB <-> 7x15.27MB) and apply 4224 overlay if requested */
    rc = cp_dmm_set_layout2a(&ctx, want_4224, state_2a, child2a);
    if (rc != OG_OK) { ctx_close(&ctx); return rc; }
    if (want_4224) {
        rc = n4224_apply_overlay(&ctx);
        if (rc != OG_OK) { ctx_close(&ctx); return rc; }
    }
#endif

    ctx_close(&ctx);
    return OG_OK;
}

/* Optional user-replaceable 640x480 24-bit Windows BMP boot splash (OPENGATE_BOOT.BMP).
 * Checks any mounted SD card first, then /setting/OPENGATE_BOOT.BMP. If absent, does nothing.
 * Paints both GRM OSD front+back buffers (phys via /dev/mem O_SYNC + im.elf VA via /proc/pid/mem)
 * for ~2.5s (aborts/restores immediately if Movie mode is entered), then restores original OSD.
 */
static int load_bmp_rgba4444(const char *path, uint16_t *out_fb) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t hdr[54];
    if (read(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) { close(fd); return -2; }
    if (hdr[0] != 'B' || hdr[1] != 'M') { close(fd); return -3; }

    uint32_t pix_off = load_le32(hdr + 10);
    int32_t  w_raw   = (int32_t)load_le32(hdr + 18);
    int32_t  h_raw   = (int32_t)load_le32(hdr + 22);
    uint16_t bpp     = (uint16_t)(hdr[28] | ((uint16_t)hdr[29] << 8));
    uint32_t comp    = load_le32(hdr + 30);
    int      topdown = (h_raw < 0);
    uint32_t w       = (w_raw > 0) ? (uint32_t)w_raw : 0u;
    uint32_t h       = (h_raw < 0) ? (uint32_t)(-h_raw) : (uint32_t)h_raw;

    if (bpp != 24u || comp != 0u || w == 0u || h == 0u || w > FX3_OSD_W || h > FX3_OSD_H) {
        close(fd);
        return -4;
    }

    /* Fill solid black opaque background (RGBA4444 = 0x000f) */
    for (uint32_t i = 0; i < FX3_OSD_PIXELS; i++) out_fb[i] = 0x000fu;

    uint32_t stride = ((w * 3u) + 3u) & ~3u;
    uint8_t row[FX3_OSD_W * 3u + 4u];
    uint32_t x0 = (FX3_OSD_W - w) / 2u;
    uint32_t y0 = (FX3_OSD_H - h) / 2u;

    if (lseek(fd, (off_t)pix_off, SEEK_SET) < 0) { close(fd); return -5; }
    for (uint32_t r = 0; r < h; r++) {
        uint32_t got = 0;
        while (got < stride) {
            ssize_t n = read(fd, row + got, stride - got);
            if (n <= 0) { close(fd); return -6; }
            got += (uint32_t)n;
        }
        uint32_t dy = y0 + (topdown ? r : (h - 1u - r));
        uint16_t *dst = out_fb + dy * FX3_OSD_W + x0;
        for (uint32_t x = 0; x < w; x++) {
            uint16_t b4 = (uint16_t)(row[x * 3u + 0u] >> 4);
            uint16_t g4 = (uint16_t)(row[x * 3u + 1u] >> 4);
            uint16_t r4 = (uint16_t)(row[x * 3u + 2u] >> 4);
            dst[x] = (uint16_t)((r4 << 12) | (g4 << 8) | (b4 << 4) | 0x000fu);
        }
    }
    close(fd);
    return 0;
}

static int load_rle_rgba4444(const char *path, uint16_t *out_fb) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t hdr[8];
    if (read(fd, hdr, 8) != 8) { close(fd); return -2; }
    if (hdr[0] != 'O' || hdr[1] != 'G' || hdr[2] != 'B' || hdr[3] != '1') { close(fd); return -3; }
    uint32_t runs = load_le32(hdr + 4);
    if (runs == 0u || runs > FX3_OSD_PIXELS) { close(fd); return -4; }

    uint16_t buf[512]; /* 256 (cnt, val) pairs per read */
    uint32_t pos = 0, done = 0;
    while (done < runs && pos < FX3_OSD_PIXELS) {
        uint32_t take = runs - done;
        if (take > 256u) take = 256u;
        size_t need = (size_t)take * 4u;
        uint8_t *dst = (uint8_t *)buf;
        size_t got = 0;
        while (got < need) {
            ssize_t n = read(fd, dst + got, need - got);
            if (n <= 0) { close(fd); return -5; }
            got += (size_t)n;
        }
        for (uint32_t i = 0; i < take && pos < FX3_OSD_PIXELS; i++) {
            uint16_t cnt = buf[i * 2u];
            uint16_t val = buf[i * 2u + 1u];
            while (cnt-- > 0 && pos < FX3_OSD_PIXELS) out_fb[pos++] = val;
        }
        done += take;
    }
    close(fd);
    while (pos < FX3_OSD_PIXELS) out_fb[pos++] = 0x000fu;
    return 0;
}

static void dcache_clean_range(const void *ptr, size_t len) {
    uintptr_t p = (uintptr_t)ptr & ~(uintptr_t)63u;
    uintptr_t end = (uintptr_t)ptr + len;
    while (p < end) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
        p += 64u;
    }
    __asm__ volatile("dsb sy" ::: "memory");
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

static void show_boot_splash(const struct og_im *im, int fd_im_ro) {
    char src_path[256];
    int mode = 0; /* 1 = RLE (/setting/opengate_boot.rle), 2 = BMP */
    if (file_exists("/setting/opengate_boot.rle")) {
        snprintf(src_path, sizeof(src_path), "/setting/opengate_boot.rle");
        mode = 1;
    } else if (find_sd_or_setting_file("OPENGATE_BOOT.BMP", src_path, sizeof(src_path))) {
        mode = 2;
    } else {
        snprintf(g_splash_diag, sizeof(g_splash_diag), "no_logo");
        return;
    }

    uint16_t *splash = (uint16_t *)malloc(FX3_OSD_BYTES);
    uint16_t *saved0 = (uint16_t *)malloc(FX3_OSD_BYTES);
    uint16_t *saved1 = (uint16_t *)malloc(FX3_OSD_BYTES);
    if (!splash || !saved0 || !saved1) {
        free(splash); free(saved0); free(saved1);
        snprintf(g_splash_diag, sizeof(g_splash_diag), "oom");
        return;
    }

    int lrc = (mode == 1) ? load_rle_rgba4444(src_path, splash) : load_bmp_rgba4444(src_path, splash);
    if (lrc != 0) {
        snprintf(g_splash_diag, sizeof(g_splash_diag), "bad_logo rc=%d path=%s", lrc, src_path);
        free(splash); free(saved0); free(saved1);
        return;
    }

    uint64_t grm = 0, scr = 0, sl0 = 0, sl1 = 0;
    uint64_t p0 = 0, p1 = 0;
    if (im->libobj_base &&
        im_read_u64(fd_im_ro, im->libobj_base + FX3_LIBOBJ_GRM_PTR_OFF, &grm) == 0 && grm >= 0x10000ULL &&
        im_read_u64(fd_im_ro, grm + 0x08ULL, &scr) == 0 && scr >= 0x10000ULL) {
        if (im_read_u64(fd_im_ro, scr + 0x60ULL, &sl0) == 0 && sl0 >= 0x10000ULL) {
            (void)im_read_u64(fd_im_ro, sl0 + 0x18ULL, &p0);
        }
        if (im_read_u64(fd_im_ro, scr + 0x68ULL, &sl1) == 0 && sl1 >= 0x10000ULL) {
            (void)im_read_u64(fd_im_ro, sl1 + 0x18ULL, &p1);
        }
    }

    /* Use cached /dev/mem (O_RDWR without O_SYNC) + explicit ARM64 dc cvac (~1.2 ms/frame vs 60 ms uncached!) */
    int mfd = open("/dev/mem", O_RDWR);

    uint16_t *fb0 = NULL, *fb1 = NULL;
    size_t len0 = 0, len1 = 0;
    void *m0 = (mfd >= 0) ? map_osd_phys(mfd, p0, &fb0, &len0) : NULL;
    void *m1 = (mfd >= 0 && p1 != p0) ? map_osd_phys(mfd, p1, &fb1, &len1) : NULL;

    if (fb0) memcpy(saved0, fb0, FX3_OSD_BYTES);
    if (fb1) memcpy(saved1, fb1, FX3_OSD_BYTES);

    if (fb0 || fb1) {
        /* Fast ~200 Hz cached memcpy + dc cvac for ~2.0s so im.elf's 30 Hz HUD redraw cannot flicker through */
        for (int t = 0; t < 400; t++) {
            if ((t & 7) == 0) {
                uint32_t sm = 0;
                if (im_read_u32(fd_im_ro, im->appfw_base + FX3_APPFW_SYSMODE_OFF, &sm) == 0 &&
                    sm == FX3_SYSMODE_MOVIE) {
                    break; /* user entered Movie mode: restore immediately */
                }
            }
            if (fb0) { memcpy(fb0, splash, FX3_OSD_BYTES); dcache_clean_range(fb0, FX3_OSD_BYTES); }
            if (fb1) { memcpy(fb1, splash, FX3_OSD_BYTES); dcache_clean_range(fb1, FX3_OSD_BYTES); }
            usleep(4000u);
        }
        /* Restore original OSD buffers cleanly */
        if (fb0) { memcpy(fb0, saved0, FX3_OSD_BYTES); dcache_clean_range(fb0, FX3_OSD_BYTES); }
        if (fb1) { memcpy(fb1, saved1, FX3_OSD_BYTES); dcache_clean_range(fb1, FX3_OSD_BYTES); }
        snprintf(g_splash_diag, sizeof(g_splash_diag),
                 "ok p0=0x%llx p1=0x%llx src=%s",
                 (unsigned long long)p0, (unsigned long long)p1, src_path);
    } else {
        snprintf(g_splash_diag, sizeof(g_splash_diag),
                 "no_fb p0=0x%llx p1=0x%llx", (unsigned long long)p0, (unsigned long long)p1);
    }

    if (m0) munmap(m0, len0);
    if (m1) munmap(m1, len1);
    if (mfd >= 0) close(mfd);
    free(splash); free(saved0); free(saved1);
}

/* Unicorn-verified (0x1df794 / 0x1df458 / 0x128438 AF frame-check PASS [1,1,1]) anamorphic
 * de-squeeze ratios for 3:2 Open Gate with Sony menu De-Squeeze OFF (keeps AF-C + Eye AF + IBIS active!).
 */
struct og_dsq_preset {
    uint8_t  num;
    uint8_t  den;
    uint16_t y43, h43;
    uint16_t y32, h32;
    const char *banner;
};

static const struct og_dsq_preset g_dsq_presets[OG_DSQ_COUNT] = {
    {  2u,  3u,  26u, 428u,   0u, 480u, "DE-SQUEEZE: OFF (3:2)"  }, /* exact S16 bytes */
    {  1u,  2u,  80u, 320u,  60u, 360u, "DE-SQUEEZE: 1.33X + AF" },
    {  4u,  9u,  98u, 283u,  80u, 320u, "DE-SQUEEZE: 1.50X + AF" },
    {  5u, 12u, 107u, 266u,  90u, 300u, "DE-SQUEEZE: 1.60X + AF" },
    { 40u, 99u, 111u, 258u,  95u, 290u, "DE-SQUEEZE: 1.65X + AF" },
    { 10u, 27u, 122u, 237u, 107u, 266u, "DE-SQUEEZE: 1.80X + AF" },
    {  1u,  3u, 134u, 213u, 120u, 240u, "DE-SQUEEZE: 2.00X + AF" },
};

static void dsq_load(uint32_t *out_idx) {
    *out_idx = 0u;
    int fd = open(OG_DSQ_PATH, O_RDONLY);
    if (fd < 0) return;
    struct og_persist rec;
    ssize_t r = read(fd, &rec, sizeof(rec));
    close(fd);
    if (r == (ssize_t)sizeof(rec) &&
        rec.magic == OG_DSQ_MAGIC &&
        rec.schema == 1u &&
        rec.inv_mode == ~rec.mode &&
        rec.mode < OG_DSQ_COUNT) {
        *out_idx = rec.mode;
    }
}

static int dsq_save(uint32_t idx) {
    if (idx >= OG_DSQ_COUNT) return OG_ERR_BAD_MODE;
    struct og_persist rec = { OG_DSQ_MAGIC, 1u, idx, ~idx };
    int fd = open(OG_DSQ_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return OG_ERR_PERSIST;
    ssize_t w = write(fd, &rec, sizeof(rec));
    int f = fsync(fd);
    close(fd);
    if (w != (ssize_t)sizeof(rec) || f != 0) { unlink(OG_DSQ_TMP); return OG_ERR_PERSIST; }
    if (rename(OG_DSQ_TMP, OG_DSQ_PATH) != 0) { unlink(OG_DSQ_TMP); return OG_ERR_PERSIST; }
    return OG_OK;
}

static int apply_desqueeze_ratio(struct og_libs *libs, struct og_im *im, uint32_t idx) {
    if (idx >= OG_DSQ_COUNT) return OG_ERR_BAD_MODE;
    struct og_ctx ctx;
    int rc = ctx_open(&ctx, libs, im);
    if (rc != OG_OK) { ctx_close(&ctx); return rc; }

    uint32_t sysmode = FX3_SYSMODE_MOVIE;
    if (im_read_u32(ctx.fd_im_mem, im->appfw_base + FX3_APPFW_SYSMODE_OFF, &sysmode) != 0 ||
        sysmode == FX3_SYSMODE_MOVIE) {
        ctx_close(&ctx);
        return OG_ERR_IN_MOVIE;
    }

    uint8_t cur[8];
    if (dom_read(&ctx, DOM_CP, 0x1df7b8u, cur, 8) != OG_OK ||
        cur[0] != 0x4fu || cur[1] != 0xf0u || cur[3] != 0x0eu ||
        cur[5] != 0x20u || cur[6] != 0x07u || cur[7] != 0xe0u) {
        ctx_close(&ctx);
        return OG_ERR_FOREIGN;
    }

    const struct og_dsq_preset *p = &g_dsq_presets[idx];
    uint8_t w_ratio[8] = { 0x4fu, 0xf0u, p->num, 0x0eu, p->den, 0x20u, 0x07u, 0xe0u };
    uint8_t r43[8] = {
        0u, 0u, (uint8_t)(p->y43 & 0xffu), (uint8_t)(p->y43 >> 8),
        0x80u, 0x02u, (uint8_t)(p->h43 & 0xffu), (uint8_t)(p->h43 >> 8)
    };
    uint8_t r32[8] = {
        0u, 0u, (uint8_t)(p->y32 & 0xffu), (uint8_t)(p->y32 >> 8),
        0x80u, 0x02u, (uint8_t)(p->h32 & 0xffu), (uint8_t)(p->h32 >> 8)
    };

    rc = dom_write_verify(&ctx, DOM_CP, 0x1df7b8u, w_ratio, 8);
    static const uint32_t tbls[3] = { 0xd2e510u, 0xd2e588u, 0xd2e600u };
    for (int t = 0; rc == OG_OK && t < 3; t++) {
        rc = dom_write_verify(&ctx, DOM_CP, tbls[t] + 0x18u, r43, 8);
        if (rc == OG_OK) rc = dom_write_verify(&ctx, DOM_CP, tbls[t] + 0x40u, r32, 8);
        if (rc == OG_OK) rc = dom_write_verify(&ctx, DOM_CP, tbls[t] + 0x68u, r43, 8);
    }
    ctx_close(&ctx);
    return rc;
}

/* Compact 5x7 uppercase bitmap font (only chars needed for clean OSD status pills) */
static const uint8_t *font5x7_glyph(char c) {
    static const struct { char ch; uint8_t rows[7]; } tbl[] = {
        {'A',{0x0e,0x11,0x11,0x1f,0x11,0x11,0x11}}, {'B',{0x1e,0x11,0x11,0x1e,0x11,0x11,0x1e}},
        {'C',{0x0e,0x11,0x10,0x10,0x10,0x11,0x0e}}, {'D',{0x1c,0x12,0x11,0x11,0x11,0x12,0x1c}},
        {'E',{0x1f,0x10,0x10,0x1e,0x10,0x10,0x1f}}, {'F',{0x1f,0x10,0x10,0x1e,0x10,0x10,0x10}},
        {'G',{0x0e,0x11,0x10,0x17,0x11,0x11,0x0f}}, {'H',{0x11,0x11,0x11,0x1f,0x11,0x11,0x11}},
        {'I',{0x0e,0x04,0x04,0x04,0x04,0x04,0x0e}}, {'K',{0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
        {'L',{0x10,0x10,0x10,0x10,0x10,0x10,0x1f}}, {'M',{0x11,0x1b,0x15,0x15,0x11,0x11,0x11}},
        {'N',{0x11,0x19,0x15,0x13,0x11,0x11,0x11}}, {'O',{0x0e,0x11,0x11,0x11,0x11,0x11,0x0e}},
        {'P',{0x1e,0x11,0x11,0x1e,0x10,0x10,0x10}}, {'Q',{0x0e,0x11,0x11,0x11,0x15,0x12,0x0d}},
        {'R',{0x1e,0x11,0x11,0x1e,0x14,0x12,0x11}}, {'S',{0x0f,0x10,0x10,0x0e,0x01,0x01,0x1e}},
        {'T',{0x1f,0x04,0x04,0x04,0x04,0x04,0x04}}, {'U',{0x11,0x11,0x11,0x11,0x11,0x11,0x0e}},
        {'V',{0x11,0x11,0x11,0x11,0x11,0x0a,0x04}}, {'W',{0x11,0x11,0x11,0x15,0x15,0x1b,0x11}},
        {'X',{0x11,0x11,0x0a,0x04,0x0a,0x11,0x11}}, {'Y',{0x11,0x11,0x0a,0x04,0x04,0x04,0x04}},
        {'Z',{0x1f,0x01,0x02,0x04,0x08,0x10,0x1f}},
        {'0',{0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}}, {'1',{0x04,0x0c,0x04,0x04,0x04,0x04,0x0e}},
        {'2',{0x0e,0x11,0x01,0x06,0x08,0x10,0x1f}}, {'3',{0x1e,0x01,0x01,0x0e,0x01,0x01,0x1e}},
        {'4',{0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}}, {'5',{0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e}},
        {'6',{0x06,0x08,0x10,0x1e,0x11,0x11,0x0e}}, {'7',{0x1f,0x01,0x02,0x04,0x08,0x08,0x08}},
        {'8',{0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}}, {'9',{0x0e,0x11,0x11,0x0f,0x01,0x02,0x0c}},
        {'.',{0x00,0x00,0x00,0x00,0x00,0x0c,0x0c}}, {':',{0x00,0x0c,0x0c,0x00,0x0c,0x0c,0x00}},
        {'-',{0x00,0x00,0x00,0x1f,0x00,0x00,0x00}}, {'+',{0x00,0x04,0x04,0x1f,0x04,0x04,0x00}},
        {'(',{0x02,0x04,0x08,0x08,0x08,0x04,0x02}}, {')',{0x08,0x04,0x02,0x02,0x02,0x04,0x08}},
        {' ',{0x00,0x00,0x00,0x00,0x00,0x00,0x00}},
    };
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
        if (tbl[i].ch == c) return tbl[i].rows;
    }
    return tbl[sizeof(tbl) / sizeof(tbl[0]) - 1].rows;
}

/* Draw a crisp, flicker-free centered OSD toast pill over the live 640x480 RGBA4444 OSD,
 * saving and restoring only the pill band (64 rows) cleanly.
 */
static void show_osd_pill_ex(const struct og_im *im, int fd_im_ro, const char *text,
                             uint16_t border_px, int ms, int abort_on_movie) {
    uint64_t grm = 0, scr = 0, sl0 = 0, sl1 = 0, p0 = 0, p1 = 0;
    if (!im->libobj_base ||
        im_read_u64(fd_im_ro, im->libobj_base + FX3_LIBOBJ_GRM_PTR_OFF, &grm) != 0 || grm < 0x10000ULL ||
        im_read_u64(fd_im_ro, grm + 0x08ULL, &scr) != 0 || scr < 0x10000ULL) return;
    if (im_read_u64(fd_im_ro, scr + 0x60ULL, &sl0) == 0 && sl0 >= 0x10000ULL)
        (void)im_read_u64(fd_im_ro, sl0 + 0x18ULL, &p0);
    if (im_read_u64(fd_im_ro, scr + 0x68ULL, &sl1) == 0 && sl1 >= 0x10000ULL)
        (void)im_read_u64(fd_im_ro, sl1 + 0x18ULL, &p1);

    int mfd = open("/dev/mem", O_RDWR);
    if (mfd < 0) return;
    uint16_t *fb0 = NULL, *fb1 = NULL;
    size_t len0 = 0, len1 = 0;
    void *m0 = map_osd_phys(mfd, p0, &fb0, &len0);
    void *m1 = (p1 != p0) ? map_osd_phys(mfd, p1, &fb1, &len1) : NULL;
    if (!fb0 && !fb1) { close(mfd); return; }

    const uint32_t band_y = 208u, band_h = 64u;
    const uint32_t pill_x = 60u, pill_w = 520u;
    const size_t band_bytes = (size_t)band_h * FX3_OSD_W * 2u;
    uint16_t *saved0 = (uint16_t *)malloc(band_bytes);
    uint16_t *saved1 = (uint16_t *)malloc(band_bytes);
    uint16_t *band   = (uint16_t *)malloc(band_bytes);
    if (!saved0 || !saved1 || !band) {
        free(saved0); free(saved1); free(band);
        if (m0) munmap(m0, len0);
        if (m1) munmap(m1, len1);
        close(mfd);
        return;
    }

    if (fb0) memcpy(saved0, fb0 + band_y * FX3_OSD_W, band_bytes);
    if (fb1) memcpy(saved1, fb1 + band_y * FX3_OSD_W, band_bytes);
    memcpy(band, fb0 ? saved0 : saved1, band_bytes);

    /* Render pill background + 3px colored border */
    for (uint32_t y = 0; y < band_h; y++) {
        for (uint32_t x = pill_x; x < pill_x + pill_w; x++) {
            int is_bdr = (y < 3u || y >= band_h - 3u || x < pill_x + 3u || x >= pill_x + pill_w - 3u);
            band[y * FX3_OSD_W + x] = is_bdr ? border_px : 0x111eu;
        }
    }

    /* Render centered 3x-scaled 5x7 crisp white text */
    uint32_t tlen = (uint32_t)strlen(text);
    const uint32_t scale = 3u;
    const uint32_t adv = 6u * scale; /* 18 px per char */
    uint32_t total_w = (tlen > 0u) ? (tlen * adv - scale) : 0u;
    uint32_t tx0 = (total_w < pill_w) ? (pill_x + (pill_w - total_w) / 2u) : (pill_x + 8u);
    uint32_t ty0 = (band_h - 7u * scale) / 2u;
    for (uint32_t i = 0; i < tlen; i++) {
        const uint8_t *g = font5x7_glyph(text[i]);
        uint32_t cx = tx0 + i * adv;
        if (cx + 5u * scale >= pill_x + pill_w - 4u) break;
        for (uint32_t ry = 0; ry < 7u; ry++) {
            for (uint32_t rx = 0; rx < 5u; rx++) {
                if (g[ry] & (0x10u >> rx)) {
                    for (uint32_t sy = 0; sy < scale; sy++)
                        for (uint32_t sx = 0; sx < scale; sx++)
                            band[(ty0 + ry * scale + sy) * FX3_OSD_W + (cx + rx * scale + sx)] = 0xffffu;
                }
            }
        }
    }

    int iters = ms / 5;
    if (iters < 20) iters = 20;
    for (int t = 0; t < iters; t++) {
        if (abort_on_movie && (t & 7) == 0) {
            uint32_t sm = 0;
            if (im_read_u32(fd_im_ro, im->appfw_base + FX3_APPFW_SYSMODE_OFF, &sm) == 0 &&
                sm == FX3_SYSMODE_MOVIE) break;
        }
        if (fb0) { memcpy(fb0 + band_y * FX3_OSD_W, band, band_bytes); dcache_clean_range(fb0 + band_y * FX3_OSD_W, band_bytes); }
        if (fb1) { memcpy(fb1 + band_y * FX3_OSD_W, band, band_bytes); dcache_clean_range(fb1 + band_y * FX3_OSD_W, band_bytes); }
        usleep(5000u);
    }

    if (fb0) { memcpy(fb0 + band_y * FX3_OSD_W, saved0, band_bytes); dcache_clean_range(fb0 + band_y * FX3_OSD_W, band_bytes); }
    if (fb1) { memcpy(fb1 + band_y * FX3_OSD_W, saved1, band_bytes); dcache_clean_range(fb1 + band_y * FX3_OSD_W, band_bytes); }

    free(saved0); free(saved1); free(band);
    if (m0) munmap(m0, len0);
    if (m1) munmap(m1, len1);
    close(mfd);
}

static void show_osd_pill(const struct og_im *im, int fd_im_ro, const char *text, uint16_t border_px, int ms) {
    show_osd_pill_ex(im, fd_im_ro, text, border_px, ms, 1);
}

/* ---- Live Movie-Mode Exposure (EL Zone False Color) & White Balance Scopes Overlay Engine ---- */
static const char *ovl_mode_name(uint32_t m) {
    switch (m) {
        case OG_OVL_FALSE_COLOR: return "FALSE COLOR ON";
        case OG_OVL_SCOPES_WB:   return "SCOPES + WB HUD";
        case OG_OVL_WB_SPOT:     return "WB + SPOT METER";
        case OG_OVL_PARADE_VEC:  return "PARADE + VECTOR";
        default:                 return "OVERLAYS OFF";
    }
}

static uint32_t ovl_mode_flags(uint32_t m) {
    switch (m) {
        case OG_OVL_FALSE_COLOR: return OG_SCOPE_FALSE_COLOR;
        case OG_OVL_SCOPES_WB:   return OG_SCOPE_WAVEFORM | OG_SCOPE_VECTORSCOPE | OG_SCOPE_SPOT_HUD;
        case OG_OVL_WB_SPOT:     return OG_SCOPE_SPOT_HUD;
        case OG_OVL_PARADE_VEC:  return OG_SCOPE_PARADE | OG_SCOPE_VECTORSCOPE;
        default:                 return 0u;
    }
}

static uint32_t ovl_load(void) {
    int fd = open(OG_OVL_PATH, O_RDONLY);
    if (fd < 0) return OG_OVL_OFF;
    struct og_persist rec;
    ssize_t r = read(fd, &rec, sizeof(rec));
    close(fd);
    if (r == (ssize_t)sizeof(rec) && rec.magic == OG_OVL_MAGIC &&
        rec.schema == 1u && rec.inv_mode == ~rec.mode && rec.mode < OG_OVL_COUNT) {
        return rec.mode;
    }
    return OG_OVL_OFF;
}

static void ovl_save(uint32_t mode) {
    if (mode >= OG_OVL_COUNT) return;
    struct og_persist rec = { OG_OVL_MAGIC, 1u, mode, ~mode };
    int fd = open(OG_OVL_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    ssize_t w = write(fd, &rec, sizeof(rec));
    int f = fsync(fd);
    close(fd);
    if (w == (ssize_t)sizeof(rec) && f == 0) (void)rename(OG_OVL_TMP, OG_OVL_PATH);
    else unlink(OG_OVL_TMP);
}

static int check_ovl_sd_override(uint32_t *out_ovl) {
    char p[256];
    if (find_sd_or_setting_file("OPENGATE.FC",     p, sizeof(p))) { *out_ovl = OG_OVL_FALSE_COLOR; return 1; }
    if (find_sd_or_setting_file("OPENGATE.SCOPES", p, sizeof(p))) { *out_ovl = OG_OVL_SCOPES_WB;   return 1; }
    if (find_sd_or_setting_file("OPENGATE.WB",     p, sizeof(p))) { *out_ovl = OG_OVL_WB_SPOT;     return 1; }
    return 0;
}

/* Live-View YUV Frame Tracker via Sony's VdfYcPinManager (cpapp-b.bin, 100% read-only):
 *   vdf_ch[1] @0x01041040 -> rotating 64-bit Bank-8 std_yc descriptor (C_DataflowInfra_StdData_YC)
 *   linked-list entry cat==0 -> 72B PIN_YC_IMAGE_SIZE_INFO:
 *     phys (Bank 8, e.g. 0x821180000), canvas (1440x1080), comp=0, bits=0, place=1 (packed UYVY), strip=0!
 *   Each frame samples 120 evenly-spaced rows via persistent /dev/pcidma (~10 ms/frame, zero impact on REC). */
#define OG_OVL_SAMPLE_ROWS 128u
#define OG_OVL_MAX_W       1920u
#define OG_C5_MAX_SLOTS    32u

static uint16_t og_rd16(const uint8_t *b) {
    return (uint16_t)b[0] | ((uint16_t)b[1] << 8);
}

static uint64_t og_rd64(const uint8_t *b) {
    return (uint64_t)load_le32(b) | ((uint64_t)load_le32(b + 4u) << 32);
}

struct og_ovl_rt {
    int       active;
    volatile int stop_paint;
    int       has_thr;
    pthread_t paint_thr;
    pthread_mutex_t mtx;
    struct og_libs *libs;
    int       mfd_osd;
    int       mfd_dmm;
    int       fd_pcidma;
    uint32_t  dmm_id;
    uint64_t  dmm_phys;
    int       dmm_held;
    void     *dmm_map_base;
    size_t    dmm_map_len;
    uint8_t  *dmm_map;
    void     *m0, *m1;
    size_t    len0, len1;
    volatile uint16_t *fb0, *fb1;
    uint8_t  *yuv_buf;
    uint32_t  yuv_buf_cap;
    uint32_t  yuv_w, yuv_h, yuv_stride;
    og_yuv_fmt_t yuv_fmt;
    uint64_t  c5_ring[OG_C5_MAX_SLOTS];
    uint64_t  c5_sig[OG_C5_MAX_SLOTS];
    uint32_t  c5_cnt, c5_cur, c5_stale, c5_cw, c5_ch, c5_uoff, c5_voy, c5_vh;
    uint32_t  frame_seq;
    uint16_t *saved0, *saved1, *scratch, *front;
    uint32_t  row_min, row_max;
    int       front_ready;
    volatile int menu_open;
};

static int ovl_cp_read(struct og_ovl_rt *rt, uint32_t cp_addr, uint8_t *out, uint32_t len) {
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur   = cp_addr + done;
        uint32_t base  = cur & ~(FX3_DMA_LINE - 1u);
        uint32_t off   = cur - base;
        uint32_t chunk = len - done;
        uint32_t max_c = FX3_DMM_BUF_SIZE - off;
        if (chunk > max_c) chunk = max_c;
        uint32_t xfer  = (off + chunk + FX3_DMA_LINE - 1u) & ~(FX3_DMA_LINE - 1u);
        if (og_sen_dma_read_fd(rt->libs, rt->fd_pcidma, base, rt->dmm_phys, xfer) != 0u) {
            return -1;
        }
        memcpy(out + done, rt->dmm_map + off, chunk);
        done += chunk;
    }
    return 0;
}

typedef struct {
    uint64_t uphy;
    uint32_t uoff, usz;
    uint16_t cw, ch, voy, vh, strip;
    uint8_t  comp, bits, place, cont;
} og_ssyc_info_t;

static int ovl_parse_ssyc(struct og_ovl_rt *rt, uint32_t sp_cp, og_ssyc_info_t *out) {
    uint8_t hdr[256];
    if (ovl_cp_read(rt, sp_cp, hdr, sizeof(hdr)) != 0) return -1;
    uint32_t cnt = load_le32(hdr + 0x0cu);
    uint32_t e0  = load_le32(hdr + 0x10u);
    if (cnt < 1u || cnt > 32u || e0 < 0x10u || e0 + 0x18u > sizeof(hdr)) return -1;

    uint32_t cur_off = e0;
    for (uint32_t k = 0; k < cnt && cur_off >= 0x10u && cur_off + 0x18u <= 0x2000u; k++) {
        uint8_t ent_buf[0x18];
        const uint8_t *ent = (cur_off + 0x18u <= sizeof(hdr)) ? (hdr + cur_off) : ent_buf;
        if (ent == ent_buf && ovl_cp_read(rt, sp_cp + cur_off, ent_buf, sizeof(ent_buf)) != 0) break;
        uint32_t cat = load_le32(ent + 0x04u);
        uint32_t po  = load_le32(ent + 0x0cu);
        uint32_t nxt = load_le32(ent + 0x14u);
        if (cat == 0u) {
            uint8_t info_buf[72];
            const uint8_t *info = (po + 72u <= sizeof(hdr)) ? (hdr + po) : info_buf;
            if (info == info_buf && ovl_cp_read(rt, sp_cp + po, info_buf, sizeof(info_buf)) != 0) return -1;
            out->uphy  = og_rd64(info + 0x08u);
            out->usz   = load_le32(info + 0x10u);
            out->uoff  = load_le32(info + 0x18u);
            out->comp  = info[0x20u];
            out->bits  = info[0x21u];
            out->place = info[0x23u];
            out->cont  = info[0x24u];
            out->cw    = og_rd16(info + 0x2eu);
            out->ch    = og_rd16(info + 0x30u);
            out->voy   = og_rd16(info + 0x34u);
            out->vh    = og_rd16(info + 0x38u);
            out->strip = og_rd16(info + 0x42u);
            return 0;
        }
        if (nxt == 0u || nxt == cur_off) break;
        cur_off = nxt;
    }
    return -1;
}

static void ovl_add_c5_slot(struct og_ovl_rt *rt, uint64_t uphy) {
    if ((uphy >> 32) != 8ULL || rt->c5_cnt >= OG_C5_MAX_SLOTS) return;
    for (uint32_t i = 0; i < rt->c5_cnt; i++) {
        if (rt->c5_ring[i] == uphy) return;
    }
    rt->c5_ring[rt->c5_cnt] = uphy;
    rt->c5_sig[rt->c5_cnt]  = 0ULL;
    rt->c5_cnt++;
}

/* Auto-discover ALL live Bank-8 10-bit comp=5 slots from k=0x38e/0x3f6 + k=0x237 SSYC pools
 * (handles up to 32 slots so dead Playback buffers left in k=0x237 after Movie<-PB return can never starve Movie!). */
static int ovl_find_comp5_ring(struct og_ovl_rt *rt) {
    uint8_t uptr_b[4];
    if (ovl_cp_read(rt, CP_DMM_G_UNITS_PTR, uptr_b, 4u) != 0) return -1;
    uint32_t units = load_le32(uptr_b);
    if (units < 0x00108000u || units >= 0x10000000u || (units & 3u) != 0u) return -1;

    rt->c5_cnt = 0u;
    rt->c5_cur = 0u;
    rt->c5_stale = 0u;
    uint32_t p237_a[16], p237_s[16];
    int n237 = 0;
    uint64_t pool_38e[16];
    int n38e = 0;

    uint8_t blk[0x50u * 32u];
    for (uint32_t bi = 0; bi < CP_DMM_N_OBJ; bi += 32u) {
        uint32_t n = CP_DMM_N_OBJ - bi;
        if (n > 32u) n = 32u;
        if (ovl_cp_read(rt, units + bi * 0x50u, blk, n * 0x50u) != 0) break;
        for (uint32_t j = 0; j < n; j++) {
            const uint8_t *o = blk + j * 0x50u;
            uint32_t key  = load_le32(o + 0x24u);
            uint32_t sz   = load_le32(o + 0x14u);
            uint32_t bank = load_le32(o + 0x0cu);
            uint32_t a    = load_le32(o + 0x08u) + load_le32(o + 0x10u);
            if (bank != 8u || a < 0x10000000u || a >= 0x7f000000u) continue;
            if (key == 0x237u && sz >= 0x0f80u && n237 < 16) {
                p237_a[n237] = a; p237_s[n237] = sz; n237++;
            } else if ((key == 0x38eu || key == 0x3f6u) && sz == 0x32a000u && n38e < 16) {
                uint64_t pa = 0x800000000ULL | (uint64_t)a;
                int dup = 0;
                for (int k = 0; k < n38e; k++) if (pool_38e[k] == pa) { dup = 1; break; }
                if (!dup) pool_38e[n38e++] = pa;
            }
        }
    }

    /* 1. Add ALL live k=0x38e / k=0x3f6 Movie comp=5 buffers FIRST */
    for (int k = 0; k < n38e; k++) {
        if (rt->c5_cnt == 0u) {
            rt->c5_cw = 1920u; rt->c5_ch = 1080u; rt->c5_uoff = 0u; rt->c5_voy = 0u; rt->c5_vh = 1080u;
        }
        ovl_add_c5_slot(rt, pool_38e[k]);
    }
    /* 2. Add ALL unique k=0x237 SSYC comp=5 buffers (updates exact cw/ch/voy/vh!) */
    for (int p = 0; p < n237; p++) {
        uint32_t ns = p237_s[p] / 0x0f80u;
        if (ns > 32u) ns = 32u;
        for (uint32_t s = 0; s < ns; s++) {
            og_ssyc_info_t info;
            if (ovl_parse_ssyc(rt, p237_a[p] + s * 0x0f80u, &info) != 0) continue;
            if ((info.uphy >> 32) == 8ULL && info.comp == 5u && info.bits == 1u &&
                info.place == 1u && info.cont == 2u &&
                info.cw >= 640u && info.cw <= OG_OVL_MAX_W && (info.cw % 32u) == 0u &&
                info.ch >= 360u && info.ch <= 1200u &&
                info.usz >= (uint32_t)(info.cw / 32u) * 40u * info.ch) {
                rt->c5_cw = info.cw; rt->c5_ch = info.ch;
                rt->c5_uoff = info.uoff; rt->c5_voy = info.voy; rt->c5_vh = info.vh;
                ovl_add_c5_slot(rt, info.uphy);
            }
        }
    }
    /* Seed initial signatures for every slot so tick 1 immediately identifies ONLY actively changing slots! */
    if (rt->c5_cnt > 0u) {
        uint32_t mid_off = (rt->c5_ch / 2u) * ((rt->c5_cw / 32u) * 40u);
        for (uint32_t s = 0; s < rt->c5_cnt; s++) {
            uint8_t b8[8];
            uint32_t pcp = (uint32_t)((rt->c5_ring[s] + (uint64_t)rt->c5_uoff + mid_off) & 0x7fffffffULL);
            if (ovl_cp_read(rt, pcp, b8, 8u) == 0) rt->c5_sig[s] = og_rd64(b8);
        }
    }
    return (rt->c5_cnt > 0u) ? 0 : -1;
}

static int ovl_dma_begin(struct og_ovl_rt *rt) {
    if (rt->dmm_held) return 0;
    rt->fd_pcidma = open("/dev/pcidma", O_RDWR);
    if (rt->fd_pcidma < 0) return -1;
    rt->dmm_phys = og_dmm_alloc(rt->libs, FX3_DMM_BUF_SIZE, &rt->dmm_id);
    if (rt->dmm_phys < 0x400000000ULL || rt->dmm_phys > 0x900000000ULL) {
        close(rt->fd_pcidma); rt->fd_pcidma = -1;
        return -2;
    }
    uint64_t pbase = rt->dmm_phys & ~0xFFFULL;
    uint64_t poff  = rt->dmm_phys - pbase;
    rt->dmm_map_len = (size_t)((poff + FX3_DMM_BUF_SIZE + 0xFFFULL) & ~0xFFFULL);
    void *dm = mmap(NULL, rt->dmm_map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                    rt->mfd_dmm, (off_t)pbase);
    if (dm == MAP_FAILED) {
        og_dmm_free(rt->libs, rt->dmm_id);
        close(rt->fd_pcidma); rt->fd_pcidma = -1;
        return -3;
    }
    rt->dmm_map_base = dm;
    rt->dmm_map = (uint8_t *)dm + poff;
    rt->dmm_held = 1;
    return 0;
}

static void ovl_dma_end(struct og_ovl_rt *rt) {
    if (rt->dmm_map_base) { munmap(rt->dmm_map_base, rt->dmm_map_len); rt->dmm_map_base = NULL; rt->dmm_map = NULL; }
    if (rt->fd_pcidma >= 0) { close(rt->fd_pcidma); rt->fd_pcidma = -1; }
    if (rt->dmm_held && rt->libs && rt->libs->osal_dyn_id) {
        og_dmm_free(rt->libs, rt->dmm_id);
        rt->dmm_held = 0; rt->dmm_id = 0; rt->dmm_phys = 0;
    }
}

static int ovl_fetch_vdf_frame(struct og_ovl_rt *rt) {
    if (ovl_dma_begin(rt) != 0) return -1;
    int ret = -1;
    /* Hardware-verified Sony FX3 7.02 VdfYcPinManager channels:
     *   Priority 1: uncompressed comp=0 8-bit UYVY (vdf_ch[1] when HDMI/USB-monitor is active)
     *   Priority 2: 10-bit comp=5 40B/32px YC422 (vdf_ch[0] when plugged, OR k=0x237 ring unplugged!) */
    static const uint32_t k_vdf_chs[3] = { 0x01041040u, 0x0103a060u, 0x010480d0u };
    og_ssyc_info_t uncomp_info, comp5_info;
    int found_uncomp = -1, found_comp5 = -1;

    for (int ci = 0; ci < 3; ci++) {
        uint8_t b8[8];
        if (ovl_cp_read(rt, k_vdf_chs[ci], b8, 8u) != 0) continue;
        uint64_t sp = og_rd64(b8);
        if ((sp >> 32) != 8ULL || (sp & 0x7fffffffULL) < 0x00100000ULL) continue;
        og_ssyc_info_t info;
        if (ovl_parse_ssyc(rt, (uint32_t)(sp & 0x7fffffffULL), &info) != 0) continue;
        if ((info.uphy >> 32) != 8ULL || info.place != 1u || info.cont != 2u) continue;
        if (info.comp == 0u && info.bits == 0u && info.strip == 0u &&
            info.cw >= 320u && info.cw <= OG_OVL_MAX_W && info.ch >= 240u && info.ch <= 1200u) {
            uncomp_info = info;
            found_uncomp = ci;
            break;
        }
        if (found_comp5 < 0 && info.comp == 5u && info.bits == 1u &&
            info.cw >= 640u && info.cw <= OG_OVL_MAX_W && (info.cw % 32u) == 0u &&
            info.ch >= 360u && info.ch <= 1200u &&
            info.usz >= (uint32_t)(info.cw / 32u) * 40u * info.ch) {
            comp5_info = info;
            found_comp5 = ci;
        }
    }

    if (found_uncomp >= 0) {
        uint32_t cw = uncomp_info.cw, ch = uncomp_info.ch;
        uint32_t src_stride = cw * 2u;
        uint32_t y_start = (uncomp_info.vh >= 240u && uncomp_info.voy + uncomp_info.vh <= ch) ? uncomp_info.voy : 0u;
        uint32_t y_span  = (uncomp_info.vh >= 240u && uncomp_info.voy + uncomp_info.vh <= ch) ? uncomp_info.vh  : ch;
        uint32_t out_h   = OG_OVL_SAMPLE_ROWS;
        if ((uint64_t)src_stride * out_h > rt->yuv_buf_cap) out_h = rt->yuv_buf_cap / src_stride;
        if (out_h < 32u) { ret = -2; goto done; }

        uint64_t base_phys = uncomp_info.uphy + (uint64_t)uncomp_info.uoff;
        for (uint32_t r = 0; r < out_h; r++) {
            uint32_t sy = y_start + ((r * y_span) + (y_span / (2u * out_h))) / out_h;
            if (sy >= ch) sy = ch - 1u;
            uint32_t row_cp = (uint32_t)((base_phys + (uint64_t)sy * src_stride) & 0x7fffffffULL);
            if (ovl_cp_read(rt, row_cp, rt->yuv_buf + r * src_stride, src_stride) != 0) {
                snprintf(g_ovl_diag, sizeof(g_ovl_diag), "vdf_dma_err r=%u cp=0x%x", r, row_cp);
                ret = -3; goto done;
            }
        }
        rt->yuv_w = cw; rt->yuv_h = out_h; rt->yuv_stride = src_stride; rt->yuv_fmt = OG_YUV_UYVY;
        rt->frame_seq++;
        g_ovl_yuv_phys = uncomp_info.uphy; g_ovl_yuv_w = cw; g_ovl_yuv_h = ch;
        const uint8_t *mid = rt->yuv_buf + (out_h / 2u) * src_stride + ((cw / 2u) & ~1u) * 2u;
        snprintf(g_ovl_diag, sizeof(g_ovl_diag), "vdf[%d] phys=0x%llx %ux%u f=%u m=%d mid=%02x%02x%02x%02x",
                 found_uncomp, (unsigned long long)uncomp_info.uphy, cw, ch, rt->frame_seq, rt->menu_open,
                 mid[0], mid[1], mid[2], mid[3]);
        ret = 0; goto done;
    }

    /* Priority 2: 10-bit comp=5 (vdf_ch[0] when plugged, OR auto-discovered k=0x237 Bank-8 ring unplugged!) */
    uint64_t c5_phys = 0ULL;
    uint32_t c5_uoff = 0u, cw = 0u, ch = 0u, voy = 0u, vh = 0u;
    const char *src_tag = "c5_vdf";
    if (found_comp5 >= 0) {
        c5_phys = comp5_info.uphy; c5_uoff = comp5_info.uoff;
        cw = comp5_info.cw; ch = comp5_info.ch; voy = comp5_info.voy; vh = comp5_info.vh;
        rt->c5_stale = 0u;
    } else {
        if (rt->c5_cnt == 0u && ovl_find_comp5_ring(rt) != 0) {
            snprintf(g_ovl_diag, sizeof(g_ovl_diag), "vdf_no_yc(unplugged)");
            ret = -1; goto done;
        }
        /* Pick freshest updated slot in the Bank-8 comp=5 ring; auto-rediscover if REC moved the ring! */
        uint32_t nb_probe = rt->c5_cw / 32u;
        uint32_t mid_off  = (rt->c5_ch / 2u) * (nb_probe * 40u);
        uint32_t pick     = rt->c5_cur % rt->c5_cnt;
        int changed = 0;
        for (uint32_t s = 0; s < rt->c5_cnt; s++) {
            uint32_t idx = (rt->c5_cur + 1u + s) % rt->c5_cnt;
            uint8_t b8[8];
            uint32_t pcp = (uint32_t)((rt->c5_ring[idx] + (uint64_t)rt->c5_uoff + mid_off) & 0x7fffffffULL);
            if (ovl_cp_read(rt, pcp, b8, 8u) == 0) {
                uint64_t sig = og_rd64(b8);
                if (sig != 0ULL && sig != ~0ULL && sig != rt->c5_sig[idx]) {
                    rt->c5_sig[idx] = sig;
                    pick = idx;
                    changed = 1;
                    break;
                }
            }
        }
        if (changed) {
            rt->c5_stale = 0u;
        } else {
            rt->c5_stale++;
            if (rt->c5_stale >= 6u) {
                /* REC start/stop reallocated Bank-8 live-view ring — immediately re-discover! */
                rt->c5_cnt = 0u;
                rt->c5_stale = 0u;
                if (ovl_find_comp5_ring(rt) != 0) { ret = -1; goto done; }
                pick = 0u;
            }
        }
        rt->c5_cur = pick;
        c5_phys = rt->c5_ring[pick]; c5_uoff = rt->c5_uoff;
        cw = rt->c5_cw; ch = rt->c5_ch; voy = rt->c5_voy; vh = rt->c5_vh;
        src_tag = "c5_b8";
    }

    uint32_t nb = cw / 32u;
    uint32_t c5_stride = nb * 40u;   /* 2400 B/row @ 1920px */
    uint32_t out_w     = nb * 4u;    /*  240 px/row UYVY */
    uint32_t out_str   = out_w * 2u; /*  480 B/row */
    uint32_t y_start   = (vh >= 360u && voy + vh <= ch) ? voy : 0u;
    uint32_t y_span    = (vh >= 360u && voy + vh <= ch) ? vh  : ch;
    uint32_t out_h     = OG_OVL_SAMPLE_ROWS;
    if ((uint64_t)out_str * out_h > rt->yuv_buf_cap) out_h = rt->yuv_buf_cap / out_str;
    if (out_h < 32u || c5_stride > 2560u) { ret = -2; goto done; }

    uint8_t row_raw[2560];
    uint64_t base_phys = c5_phys + (uint64_t)c5_uoff;
    uint32_t exact_tot = 0u;
    for (uint32_t r = 0; r < out_h; r++) {
        uint32_t sy = y_start + ((r * y_span) + (y_span / (2u * out_h))) / out_h;
        if (sy >= ch) sy = ch - 1u;
        uint32_t row_cp = (uint32_t)((base_phys + (uint64_t)sy * c5_stride) & 0x7fffffffULL);
        if (ovl_cp_read(rt, row_cp, row_raw, c5_stride) != 0) {
            snprintf(g_ovl_diag, sizeof(g_ovl_diag), "c5_dma_err r=%u cp=0x%x", r, row_cp);
            ret = -3; goto done;
        }
        exact_tot += og_decode_comp5_row(row_raw, nb, rt->yuv_buf + r * out_str);
    }

    rt->yuv_w = out_w; rt->yuv_h = out_h; rt->yuv_stride = out_str; rt->yuv_fmt = OG_YUV_UYVY;
    rt->frame_seq++;
    g_ovl_yuv_phys = c5_phys; g_ovl_yuv_w = cw; g_ovl_yuv_h = ch;

    const uint8_t *mid = rt->yuv_buf + (out_h / 2u) * out_str + ((out_w / 2u) & ~1u) * 2u;
    snprintf(g_ovl_diag, sizeof(g_ovl_diag), "%s phys=0x%llx %ux%u->%ux%u f=%u ex=%u%% mid=%02x%02x%02x%02x",
             src_tag, (unsigned long long)c5_phys, cw, ch, out_w, out_h, rt->frame_seq,
             (exact_tot * 100u) / (nb * out_h), mid[0], mid[1], mid[2], mid[3]);
    ret = 0;
done:
    ovl_dma_end(rt);
    return ret;
}

/* Uncached (O_SYNC) probe for full-screen Sony Menu / Fn / Dialog:
 * Require top strip (y=4) + left edge (x=1) + right edge (x=639) to be opaque AND NOT the FX3's
 * bright-red REC emphasis border (R>=11, G<=4, B<=4) so scopes stay live while rolling! */
static inline int is_menu_edge_px(uint16_t px) {
    uint32_t a = px & 0xFu;
    if (a < 0xEu) return 0;
    uint32_t r = (px >> 12) & 0xFu, g = (px >> 8) & 0xFu, b = (px >> 4) & 0xFu;
    if (r >= 11u && g <= 4u && b <= 4u) return 0; /* Sony FX3 Red REC border! */
    return 1;
}

static int probe_sony_menu_open(const struct og_ovl_rt *rt) {
    const volatile uint16_t *fbs[2] = { rt->fb0, rt->fb1 };
    for (int bi = 0; bi < 2; bi++) {
        const volatile uint16_t *fb = fbs[bi];
        if (!fb) continue;
        int top = 0, left = 0, right = 0;
        for (uint32_t x = 160u; x <= 480u; x += 20u) {
            if (is_menu_edge_px(fb[4u * FX3_OSD_W + x])) top++;
        }
        for (uint32_t y = 120u; y <= 360u; y += 20u) {
            if (is_menu_edge_px(fb[y * FX3_OSD_W + 1u])) left++;
            if (is_menu_edge_px(fb[y * FX3_OSD_W + (FX3_OSD_W - 1u)])) right++;
        }
        if (top >= 12 && left >= 9 && right >= 9) return 1;
    }
    return 0;
}

/* Dedicated O_SYNC (uncached) 160Hz OSD compositor:
 *   - Writes ONLY exact non-zero overlay pixels directly to DRAM (zero 64-byte cache-line corruption
 *     of Sony's live OSD or menu probe pixels, using 64-bit 4-pixel stores for speed!)
 *   - Leaves top 10 rows (y=0..9) + outer 4px edges (x=0..3, x=636..639) untouched for Menu detection! */
static void *ovl_paint_worker(void *arg) {
    struct og_ovl_rt *rt = (struct og_ovl_rt *)arg;
    uint32_t tick = 0;
    while (!rt->stop_paint) {
        if ((tick++ % 2u) == 0u) {
            rt->menu_open = probe_sony_menu_open(rt);
        }
        if (rt->front_ready && rt->front && !rt->menu_open) {
            pthread_mutex_lock(&rt->mtx);
            const uint16_t *src = rt->front;
            volatile uint16_t *f0 = rt->fb0;
            volatile uint16_t *f1 = rt->fb1;
            uint32_t y0 = rt->row_min;
            if (y0 < 10u) y0 = 10u; /* reserve y=0..9 untouched for Sony Menu header detection */
            uint32_t y1 = rt->row_max;
            if (y0 <= y1 && y1 < FX3_OSD_H) {
                for (uint32_t y = y0; y <= y1; y++) {
                    const uint16_t *sr = src + y * FX3_OSD_W;
                    volatile uint16_t *d0 = f0 ? (f0 + y * FX3_OSD_W) : NULL;
                    volatile uint16_t *d1 = f1 ? (f1 + y * FX3_OSD_W) : NULL;
                    for (uint32_t x = 4u; x + 4u <= FX3_OSD_W - 4u; x += 4u) {
                        uint16_t p0 = sr[x], p1 = sr[x + 1u], p2 = sr[x + 2u], p3 = sr[x + 3u];
                        if (p0 && p1 && p2 && p3) {
                            uint64_t q = (uint64_t)p0 | ((uint64_t)p1 << 16) |
                                         ((uint64_t)p2 << 32) | ((uint64_t)p3 << 48);
                            if (d0) *(volatile uint64_t *)(d0 + x) = q;
                            if (d1) *(volatile uint64_t *)(d1 + x) = q;
                        } else if (p0 | p1 | p2 | p3) {
                            if (p0) { if (d0) d0[x] = p0; if (d1) d1[x] = p0; }
                            if (p1) { if (d0) d0[x+1u] = p1; if (d1) d1[x+1u] = p1; }
                            if (p2) { if (d0) d0[x+2u] = p2; if (d1) d1[x+2u] = p2; }
                            if (p3) { if (d0) d0[x+3u] = p3; if (d1) d1[x+3u] = p3; }
                        }
                    }
                }
            }
            pthread_mutex_unlock(&rt->mtx);
        }
        usleep(4000u);
    }
    return NULL;
}

static void ovl_rt_close(struct og_ovl_rt *rt) {
    if (!rt->active) return;
    rt->stop_paint = 1;
    if (rt->has_thr) {
        pthread_join(rt->paint_thr, NULL);
        rt->has_thr = 0;
    }
    pthread_mutex_destroy(&rt->mtx);
    if (!rt->menu_open) {
        /* Clear our overlay pixels cleanly (Sony's GRM immediately repaints its live HUD) */
        if (rt->fb0 && rt->saved0) memcpy((void *)rt->fb0, rt->saved0, FX3_OSD_BYTES);
        if (rt->fb1 && rt->saved1) memcpy((void *)rt->fb1, rt->saved1, FX3_OSD_BYTES);
    }
    free(rt->saved0); free(rt->saved1); free(rt->scratch); free(rt->front); free(rt->yuv_buf);
    if (rt->m0)   munmap(rt->m0, rt->len0);
    if (rt->m1)   munmap(rt->m1, rt->len1);
    ovl_dma_end(rt);
    if (rt->mfd_dmm >= 0)   close(rt->mfd_dmm);
    if (rt->mfd_osd >= 0)   close(rt->mfd_osd);
    memset(rt, 0, sizeof(*rt));
    rt->mfd_osd   = -1;
    rt->mfd_dmm   = -1;
    rt->fd_pcidma = -1;
}

static int ovl_rt_open(struct og_ovl_rt *rt, struct og_libs *libs, struct og_im *im, int fd_im_ro) {
    if (rt->active) return 0;
    memset(rt, 0, sizeof(*rt));
    rt->libs      = libs;
    rt->mfd_osd   = -1;
    rt->mfd_dmm   = -1;
    rt->fd_pcidma = -1;
    pthread_mutex_init(&rt->mtx, NULL);

    uint64_t grm = 0, scr = 0, sl0 = 0, sl1 = 0, p0 = 0, p1 = 0;
    if (!im->libobj_base ||
        im_read_u64(fd_im_ro, im->libobj_base + FX3_LIBOBJ_GRM_PTR_OFF, &grm) != 0 || grm < 0x10000ULL ||
        im_read_u64(fd_im_ro, grm + 0x08ULL, &scr) != 0 || scr < 0x10000ULL) {
        pthread_mutex_destroy(&rt->mtx);
        return -2;
    }
    if (im_read_u64(fd_im_ro, scr + 0x60ULL, &sl0) == 0 && sl0 >= 0x10000ULL)
        (void)im_read_u64(fd_im_ro, sl0 + 0x18ULL, &p0);
    if (im_read_u64(fd_im_ro, scr + 0x68ULL, &sl1) == 0 && sl1 >= 0x10000ULL)
        (void)im_read_u64(fd_im_ro, sl1 + 0x18ULL, &p1);

    /* Uncached O_SYNC for GRM OSD + /dev/mem fd (DMM 0x192 + /dev/pcidma acquired ONLY during ~1.5ms burst!) */
    rt->mfd_osd   = open("/dev/mem", O_RDWR | O_SYNC);
    rt->mfd_dmm   = open("/dev/mem", O_RDWR | O_SYNC);
    if (rt->mfd_osd < 0 || rt->mfd_dmm < 0) goto fail;

    uint16_t *fb0_tmp = NULL, *fb1_tmp = NULL;
    rt->m0 = map_osd_phys(rt->mfd_osd, p0, &fb0_tmp, &rt->len0);
    rt->m1 = (p1 != p0) ? map_osd_phys(rt->mfd_osd, p1, &fb1_tmp, &rt->len1) : NULL;
    rt->fb0 = fb0_tmp;
    rt->fb1 = fb1_tmp;
    if (!rt->fb0 && !rt->fb1) goto fail;

    rt->yuv_buf_cap = OG_OVL_MAX_W * OG_OVL_SAMPLE_ROWS * 2u;
    rt->yuv_buf = (uint8_t *)malloc(rt->yuv_buf_cap);
    rt->saved0  = (uint16_t *)malloc(FX3_OSD_BYTES);
    rt->saved1  = (uint16_t *)malloc(FX3_OSD_BYTES);
    rt->scratch = (uint16_t *)calloc(1, FX3_OSD_BYTES);
    rt->front   = (uint16_t *)calloc(1, FX3_OSD_BYTES);
    if (!rt->yuv_buf || !rt->saved0 || !rt->saved1 || !rt->scratch || !rt->front) goto fail;
    if (rt->fb0) memcpy(rt->saved0, (const void *)rt->fb0, FX3_OSD_BYTES);
    if (rt->fb1) memcpy(rt->saved1, (const void *)rt->fb1, FX3_OSD_BYTES);

    rt->active = 1;
    rt->stop_paint = 0;
    if (pthread_create(&rt->paint_thr, NULL, ovl_paint_worker, rt) == 0) {
        rt->has_thr = 1;
    }
    return 0;
fail:
    rt->active = 1;
    ovl_rt_close(rt);
    return -3;
}

static void ovl_rt_render_frame(struct og_ovl_rt *rt, uint32_t ovl_mode) {
    if (!rt->active || ovl_mode == OG_OVL_OFF || rt->menu_open) return;
    if (ovl_fetch_vdf_frame(rt) != 0) return;

    char p709[256];
    og_gamma_t gamma = find_sd_or_setting_file("OPENGATE.REC709", p709, sizeof(p709))
                       ? OG_GAMMA_REC709 : OG_GAMMA_SLOG3;
    og_yuv_frame_t fr;
    memset(&fr, 0, sizeof(fr));
    fr.y_plane    = rt->yuv_buf;
    fr.uv_plane   = NULL;
    fr.width      = rt->yuv_w;
    fr.height     = rt->yuv_h;
    fr.y_stride   = rt->yuv_stride;
    fr.uv_stride  = 0u;
    fr.fmt        = rt->yuv_fmt;
    fr.gamma      = gamma;
    fr.full_range = (gamma == OG_GAMMA_SLOG3) ? 1u : 0u;

    og_scope_cfg_t cfg = { ovl_mode_flags(ovl_mode), 12u, 12u };
    memset(rt->scratch, 0, FX3_OSD_BYTES);
    if (og_scopes_render(&fr, rt->scratch, FX3_OSD_W, FX3_OSD_H, &cfg, 0, &g_ovl_tel) == 0) {
        /* Compute tight vertical bounding band so 200Hz painter only touches active overlay rows */
        uint32_t rmin = FX3_OSD_H, rmax = 0;
        for (uint32_t y = 0; y < FX3_OSD_H; y++) {
            const uint16_t *row = rt->scratch + y * FX3_OSD_W;
            for (uint32_t x = 0; x < FX3_OSD_W - 1u; x++) {
                if (row[x]) {
                    if (y < rmin) rmin = y;
                    if (y > rmax) rmax = y;
                    break;
                }
            }
        }
        pthread_mutex_lock(&rt->mtx);
        memcpy(rt->front, rt->scratch, FX3_OSD_BYTES);
        rt->row_min = rmin;
        rt->row_max = rmax;
        rt->front_ready = 1;
        pthread_mutex_unlock(&rt->mtx);
    }
}

static void write_status_file(const struct og_im *im, uint32_t sysmode, int c1_val, const char *note) {
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s.tmp", OG_STATUS_PATH);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp,
        "pid=%d im_pid=%d applied=%d cur_mode=%u want_mode=%u dsq=%u(%s) ovl=%u(%s) last_rc=%d\n"
        "sysmode=%u c1_count=%d c1_addr0=0x%llx c1_val=%d toggles=%u applies=%u\n"
        "libmpr=0x%llx appfw=0x%llx libobj=0x%llx\n"
        "ovl_yuv=%s ire=%.1f ev=%+.2f dk=%+.0f dgm=%+.1f\n"
        "splash=%s\n"
        "note=%s\n",
        (int)getpid(), im->pid, g_applied_once, g_cur_mode, g_want_mode, g_dsq_idx,
        g_dsq_presets[g_dsq_idx < OG_DSQ_COUNT ? g_dsq_idx : 0u].banner,
        g_ovl_mode, ovl_mode_name(g_ovl_mode), g_last_rc,
        sysmode, im->c1_count, (unsigned long long)(im->c1_count > 0 ? im->c1_addrs[0] : 0ULL),
        c1_val, g_toggle_count, g_apply_count,
        (unsigned long long)im->libmpr_base, (unsigned long long)im->appfw_base,
        (unsigned long long)im->libobj_base, g_ovl_diag,
        g_ovl_tel.ire_pct, g_ovl_tel.stops_ev, g_ovl_tel.delta_kelvin, g_ovl_tel.delta_gm,
        g_splash_diag, note ? note : "");
    fclose(fp);
    (void)rename(tmp, OG_STATUS_PATH);
}

/* Read-only live verification of all 7 hardware subsystems (0 memory/flash writes). */
static int run_self_check(void) {
    FILE *fp = fopen(OG_SELFCHECK_PATH, "w");
    if (!fp) return 10;
    fprintf(fp, "opengated self-check start pid=%d euid=%u\n", (int)getpid(), (unsigned)geteuid());

    struct og_libs libs;
    int rc = load_sony_libs(&libs);
    fprintf(fp, "1_libs: rc=%d osal_valloc=%p osal_snd_sync=%p osal_dyn_id=%p\n",
            rc, (void *)libs.osal_valloc, (void *)libs.osal_snd_sync, (void *)libs.osal_dyn_id);
    if (rc != OG_OK) { fclose(fp); return 11; }

    struct og_im im;
    memset(&im, 0, sizeof(im));
    im.pid = find_im_pid();
    fprintf(fp, "2_im_pid: %d\n", im.pid);
    if (im.pid <= 0) { fclose(fp); return 12; }

    rc = find_im_maps(&im);
    fprintf(fp, "3_im_maps: rc=%d libmpr=0x%llx appfw=0x%llx libobj=0x%llx\n",
            rc, (unsigned long long)im.libmpr_base,
            (unsigned long long)im.appfw_base, (unsigned long long)im.libobj_base);
    if (rc != OG_OK) { fclose(fp); return 13; }

    struct og_ctx ctx;
    rc = ctx_open(&ctx, &libs, &im);
    fprintf(fp, "4_ctx_open: rc=%d dmm_phys=0x%llx\n", rc, (unsigned long long)ctx.dmm_phys);
    if (rc != OG_OK) { ctx_close(&ctx); fclose(fp); return 14; }

    uint32_t sysmode = 0xdeadbeefu;
    int sm_ok = (im_read_u32(ctx.fd_im_mem, im.appfw_base + FX3_APPFW_SYSMODE_OFF, &sysmode) == 0);
    int c1_n = find_c1_addrs(ctx.fd_im_mem, &im);
    uint32_t c1_v0 = 0xdeadbeefu;
    if (c1_n > 0) (void)im_read_u32(ctx.fd_im_mem, im.c1_addrs[0], &c1_v0);
    fprintf(fp, "5_im_state: sm_ok=%d sysmode=%u c1_count=%d c1_addr0=0x%llx c1_val0=%u\n",
            sm_ok, sysmode, c1_n,
            (unsigned long long)(c1_n > 0 ? im.c1_addrs[0] : 0ULL), c1_v0);

    /* Verify ALL 38 guards across cpapp-b.bin, av-cam.bin, and libmpr.so (read-only!) */
    uint8_t cur[64];
    int g_ok = 0, g_fail = 0;
    for (uint32_t i = 0; i < FX3_GUARD_COUNT; i++) {
        const struct fx3_guard *g = &FX3_GUARDS[i];
        int r = dom_read(&ctx, g->dom, g->addr, cur, g->len);
        if (r == OG_OK && memcmp(cur, FX3_POOL + g->off, g->len) == 0) g_ok++;
        else g_fail++;
    }
    fprintf(fp, "6_guards: ok=%d/%u fail=%d\n", g_ok, (unsigned)FX3_GUARD_COUNT, g_fail);

#if OG_ENABLE_4224
    /* Verify coprocessor DMM layout 0x2a (read-only!) */
    int live_3f1 = 0, state_2a = -1;
    int dmm2a_rc = cp_dmm_check_layout2a(&ctx, 1, &live_3f1, &state_2a, NULL);
    fprintf(fp, "8_dmm_2a: rc=%d state=%d live_3f1=%d\n", dmm2a_rc, state_2a, live_3f1);
#endif

    /* Quick 1-pulse Tally LED test (0x6a ON 120ms -> OFF) */
    int led_rc = indctr_set_led(&libs, 0x6a, 1);
    usleep(120000);
    (void)indctr_set_led(&libs, 0x6a, 0);
    fprintf(fp, "7_tally_uipc: rc=%d\n", led_rc);

    /* Verify USB-C SSD Slot-2 guards + libc svc #0 (100% read-only!) */
    char ssd_diag[96];
    int ssd_rc = og_usb_ssd_selfcheck(im.pid, ssd_diag, sizeof(ssd_diag));
    fprintf(fp, "9_usb_ssd: rc=%d del_count=%d %s\n", ssd_rc, im.del_count, ssd_diag);

    ctx_close(&ctx);
#if OG_ENABLE_4224
    int pass = (sm_ok && c1_n > 0 && g_fail == 0 && g_ok == (int)FX3_GUARD_COUNT && led_rc == 0 && dmm2a_rc == OG_OK && state_2a >= 0 && ssd_rc == 0);
#else
    int pass = (sm_ok && c1_n > 0 && g_fail == 0 && g_ok == (int)FX3_GUARD_COUNT && led_rc == 0 && ssd_rc == 0);
#endif
    fprintf(fp, "SELF_CHECK_PASS=%d\n", pass);
    fclose(fp);
    return pass ? 0 : 15;
}

static void daemonize(void) {
    pid_t p = fork();
    if (p < 0) _exit(1);
    if (p > 0) _exit(0);
    (void)setsid();
    p = fork();
    if (p < 0) _exit(1);
    if (p > 0) _exit(0);
    (void)chdir("/");
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        (void)dup2(devnull, 0);
        (void)dup2(devnull, 1);
        (void)dup2(devnull, 2);
        if (devnull > 2) close(devnull);
    }
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "--self-check") == 0) {
        return run_self_check();
    }

    int from_fserr = (argc >= 2 && strcmp(argv[1], "--from-fserr") == 0);
    if (from_fserr) {
        daemonize();
    }

    /* Single-instance lock (fserr.sh fires twice per wake: /tmp @ 292ms and /log @ 364ms) */
    int lock_fd = open(OG_LOCK_PATH, O_CREAT | O_RDWR, 0600);
    if (lock_fd < 0) return 1;
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        close(lock_fd);
        return 0; /* already running */
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);

    /* Wait briefly for post-hibernation resume to finish settling */
    if (from_fserr) usleep(1000000);

    /* Drop stale nflasha5 dentry/inode cache once on wake so /usr reflects on-disk files cleanly */
    {
        int dcfd = open("/proc/sys/vm/drop_caches", O_WRONLY);
        if (dcfd >= 0) { (void)write(dcfd, "3\n", 2); close(dcfd); }
    }

    struct og_libs libs;
    for (int tries = 0; tries < 50; tries++) {
        if (load_sony_libs(&libs) == OG_OK) break;
        usleep(200000);
    }
    if (!libs.osal_valloc || !libs.osal_dyn_id) return 2;

    struct og_im im;
    memset(&im, 0, sizeof(im));
    for (int tries = 0; tries < 100; tries++) {
        im.pid = find_im_pid();
        if (im.pid > 0 && find_im_maps(&im) == OG_OK) break;
        usleep(200000);
    }
    if (im.pid <= 0 || !im.libmpr_base) return 3;

    char mem_path[64];
    snprintf(mem_path, sizeof(mem_path), "/proc/%d/mem", im.pid);
    int fd_im_ro = open(mem_path, O_RDONLY);
    if (fd_im_ro < 0) return 4;
    int fd_devmem_ro = open("/dev/mem", O_RDONLY);

    /* Determine desired boot mode (SD override > /setting/open_gate.dat > default) */
    uint32_t boot_mode = OG_DEFAULT_BOOT_MODE;
    int has_override = check_override(&boot_mode);
    if (!has_override) {
        persist_load(&boot_mode);
    }
    dsq_load(&g_dsq_idx);
    g_ovl_mode = ovl_load();
    {
        uint32_t sd_ovl = OG_OVL_OFF;
        if (check_ovl_sd_override(&sd_ovl)) g_ovl_mode = sd_ovl;
    }
    g_want_mode = boot_mode;
    write_status_file(&im, 99, 0, "boot_ready");

    struct og_ovl_rt ovl_rt;
    memset(&ovl_rt, 0, sizeof(ovl_rt));
    ovl_rt.mfd_osd   = -1;
    ovl_rt.mfd_dmm   = -1;
    ovl_rt.fd_pcidma = -1;
    uint32_t hold_ticks = 0;
    int toggled_while_held = 0;
    uint32_t mov_c1_ticks = 0;
    int mov_c1_held = 0;
    uint64_t del_press_ms = 0ULL;
    int del_held = 0;
    uint64_t doom_del_ms = 0ULL;
    int doom_del_held = 0;
    int usb_ssd_armed = 0;
    uint32_t usb_ssd_seen_gb = 0u;
    uint64_t usb_ssd_poll_ms = 0ULL;
    uint32_t tick = 0;

    for (;;) {
        uint32_t sysmode = FX3_SYSMODE_MOVIE;
        if (im_read_u32(fd_im_ro, im.appfw_base + FX3_APPFW_SYSMODE_OFF, &sysmode) != 0) {
            /* im.elf restarted? re-acquire */
            close(fd_im_ro);
            usleep(500000);
            im.pid = find_im_pid();
            if (im.pid > 0 && find_im_maps(&im) == OG_OK) {
                im.c1_count = 0;
                im.del_count = 0;
                usb_ssd_armed = 0;
                usb_ssd_seen_gb = 0u;
                snprintf(mem_path, sizeof(mem_path), "/proc/%d/mem", im.pid);
                fd_im_ro = open(mem_path, O_RDONLY);
            }
            if (fd_im_ro < 0) { usleep(500000); continue; }
            continue;
        }

        /* Re-check SD overrides every 2s so inserting an OPENGATE.OFF card takes effect cleanly */
        if ((tick % 20u) == 0u) {
            uint32_t ov = 0;
            if (check_override(&ov)) {
                has_override = 1;
                if (ov != g_want_mode) {
                    g_want_mode = ov;
                    g_applied_once = 0;
                }
            }
        }

        /* Track if Movie mode ran since boot/wake (and specifically while in Stock 16:9) */
        if (sysmode == FX3_SYSMODE_MOVIE) {
#if OG_ENABLE_4224
            g_movie_ran = 1;
#endif
            if (g_applied_once && g_cur_mode == OG_MODE_PLAYBACK_ONLY) {
                g_movie_in_pb = 1;
            }
        }

        /* Every 1s (in ANY mode!), check av-cam.bin sentinel (0xbf8e70):
         * if Sony reloaded av-cam.bin to stock (0x08701000) after warm wake/suspend, mark
         * g_applied_once = 0 immediately so we re-apply as soon as camera is not in Movie mode! */
        if (g_applied_once && (tick % 10u) == 0u) {
            if (fd_devmem_ro >= 0) {
                uint32_t sw = 0;
                if (pread(fd_devmem_ro, &sw, 4, (off_t)(FX3_AVCAM_PHYS_BASE + FX3_AVCAM_SENTINEL_OFF)) == 4 &&
                    sw == FX3_AVCAM_SENTINEL_STOCK) {
                    im.c1_count = 0;       /* force fresh InfraInput lookup after warm wake! */
                    im.del_count = 0;
                    usb_ssd_armed = 0;     /* wake back in stock USB-C mode */
                    usb_ssd_seen_gb = 0u;
#if OG_ENABLE_4224
                    g_movie_ran = 0;       /* Movie pipeline is fresh after wake! */
#endif
                    g_movie_in_pb = 0;     /* Movie pipeline is fresh after wake! */
                    g_splash_shown = 0;    /* allow boot splash again on fresh wake! */
                    if (g_want_mode != OG_MODE_OFF) {
                        g_applied_once = 0;
                    }
                }
            }
        }

        /* Also refresh InfraInput C1 address every 2s when idle in Photo mode so it can never go stale */
        if (sysmode != FX3_SYSMODE_MOVIE && hold_ticks == 0 && (tick % 20u) == 0u) {
            find_c1_addrs(fd_im_ro, &im);
        }

        /* Initial / pending mode apply whenever NOT in Movie mode */
        if (!g_applied_once && sysmode != FX3_SYSMODE_MOVIE) {
            if (g_dsq_idx != 0u) (void)apply_desqueeze_ratio(&libs, &im, 0u); /* normalize S16 before reconcile */
            int rc = reconcile(&libs, &im, g_want_mode);
            g_last_rc = rc;
            if (rc == OG_OK) {
                g_cur_mode = g_want_mode;
                g_applied_once = 1;
                g_movie_in_pb = 0;
                g_apply_count++;
                if ((g_cur_mode == OG_MODE_OPEN_GATE_4K || g_cur_mode == OG_MODE_OPEN_GATE_4224) && g_dsq_idx != 0u) {
                    (void)apply_desqueeze_ratio(&libs, &im, g_dsq_idx);
                }
                find_c1_addrs(fd_im_ro, &im);
                write_status_file(&im, sysmode, 0, "applied_boot");
                if (g_cur_mode == OG_MODE_OPEN_GATE_4224) {
                    tally_blink(&libs, 3, 100, 100);
                } else if (g_cur_mode == OG_MODE_OPEN_GATE_4K) {
                    tally_blink(&libs, 2, 120, 120);
                } else if (g_cur_mode == OG_MODE_SQ60) {
                    tally_blink(&libs, 4, 80, 80);
                } else if (g_cur_mode == OG_MODE_PLAYBACK_ONLY) {
                    tally_blink(&libs, 1, 450, 0);
                }
                if (!g_splash_shown) {
                    g_splash_shown = 1;
                    show_boot_splash(&im, fd_im_ro);
                    if (g_cur_mode == OG_MODE_OPEN_GATE_4224) {
                        show_osd_pill(&im, fd_im_ro, "OPEN GATE 4.2K ON", 0xfb3fu, 1000);
                    } else if (g_cur_mode == OG_MODE_OPEN_GATE_4K) {
                        show_osd_pill(&im, fd_im_ro, "OPEN GATE 3.8K ON", 0x3f6fu, 1000);
                    } else if (g_cur_mode == OG_MODE_SQ60) {
                        show_osd_pill(&im, fd_im_ro, "OPEN GATE SQ 60-24P", 0x3ffeu, 1000);
                    } else if (g_cur_mode == OG_MODE_PLAYBACK_ONLY) {
                        show_osd_pill(&im, fd_im_ro, "STOCK 16:9 + 3:2 PB", 0x49ffu, 1000);
                    }
                    write_status_file(&im, sysmode, 0, "applied_boot_splash");
                }
            } else {
                write_status_file(&im, sysmode, 0, "apply_retry");
                usleep(500000);
            }
        }

        /* Poll live C1 (0x00000066) button in Photo mode:
         *   - Short tap (100ms..500ms, released) while 3.8K or 4.2K active -> cycle De-Squeeze + AF!
         *   - Long hold (>= 1.5s) -> cycle 3.8K -> 4.2K 300M -> S&Q 60->24P -> Stock 16:9 -> 3.8K
         */
        int c1_down = 0;
        if (!has_override && sysmode != FX3_SYSMODE_MOVIE) {
            c1_down = read_c1_pressed(fd_im_ro, &im);
            if (c1_down) {
                if (!toggled_while_held) {
                    hold_ticks++;
                    if (hold_ticks >= OG_C1_HOLD_TICKS) {
                        uint32_t next_mode;
#if OG_ENABLE_4224
                        if (g_want_mode == OG_MODE_OPEN_GATE_4K) next_mode = OG_MODE_OPEN_GATE_4224;
                        else if (g_want_mode == OG_MODE_OPEN_GATE_4224) next_mode = OG_MODE_SQ60;
                        else if (g_want_mode == OG_MODE_SQ60) next_mode = OG_MODE_PLAYBACK_ONLY;
                        else next_mode = OG_MODE_OPEN_GATE_4K;
#else
                        if (g_want_mode == OG_MODE_OPEN_GATE_4K) next_mode = OG_MODE_SQ60;
                        else if (g_want_mode == OG_MODE_SQ60) next_mode = OG_MODE_PLAYBACK_ONLY;
                        else next_mode = OG_MODE_OPEN_GATE_4K;
#endif

                        int is_next_og = (next_mode == OG_MODE_OPEN_GATE_4K || next_mode == OG_MODE_OPEN_GATE_4224);
                        int is_cur_og  = (g_cur_mode == OG_MODE_OPEN_GATE_4K || g_cur_mode == OG_MODE_OPEN_GATE_4224);
                        const char *reboot_msg = (next_mode == OG_MODE_OPEN_GATE_4224) ? "REBOOT FOR 4.2K"
                                               : (next_mode == OG_MODE_OPEN_GATE_4K)   ? "REBOOT FOR 3.8K"
                                               : (next_mode == OG_MODE_SQ60)           ? "REBOOT FOR SQ60"
                                                                                       : "REBOOT FOR 16:9";

                        if ((is_next_og || next_mode == OG_MODE_SQ60) && g_movie_in_pb) {
                            g_want_mode = next_mode;
                            g_toggle_count++;
                            (void)persist_save(next_mode);
                            write_status_file(&im, sysmode, 1, "c1_saved_reboot_for_og");
                            tally_blink(&libs, 3, 100, 100);
                            show_osd_pill(&im, fd_im_ro, reboot_msg, 0xf33fu, 1100);
                        } else {
                            if (is_cur_og && g_dsq_idx != 0u) {
                                (void)apply_desqueeze_ratio(&libs, &im, 0u); /* restore S16 2/3 before reconcile */
                            }
                            int rc = reconcile(&libs, &im, next_mode);
                            g_last_rc = rc;
                            if (rc == OG_OK) {
                                g_cur_mode = next_mode;
                                g_want_mode = next_mode;
                                g_applied_once = 1;
                                g_toggle_count++;
                                g_apply_count++;
                                if (is_next_og && g_dsq_idx != 0u) {
                                    (void)apply_desqueeze_ratio(&libs, &im, g_dsq_idx);
                                }
                                (void)persist_save(next_mode);
                                write_status_file(&im, sysmode, 1, "c1_toggled");
                                if (next_mode == OG_MODE_OPEN_GATE_4224) {
                                    tally_blink(&libs, 3, 100, 100);
                                    show_osd_pill(&im, fd_im_ro, "OPEN GATE 4.2K ON", 0xfb3fu, 1100);
                                } else if (next_mode == OG_MODE_OPEN_GATE_4K) {
                                    tally_blink(&libs, 2, 120, 120);
                                    show_osd_pill(&im, fd_im_ro, "OPEN GATE 3.8K ON", 0x3f6fu, 1100);
                                } else if (next_mode == OG_MODE_SQ60) {
                                    tally_blink(&libs, 4, 80, 80);
                                    show_osd_pill(&im, fd_im_ro, "OPEN GATE SQ 60-24P", 0x3ffeu, 1100);
                                } else {
                                    tally_blink(&libs, 1, 450, 0);
                                    show_osd_pill(&im, fd_im_ro, "STOCK 16:9 + 3:2 PB", 0x49ffu, 1100);
                                }
                            } else if (rc == OG_ERR_DMM_LIVE) {
                                /* Movie mode already divided 0x3f1; persist target and prompt quick power cycle! */
                                if (is_cur_og && g_dsq_idx != 0u) {
                                    (void)apply_desqueeze_ratio(&libs, &im, g_dsq_idx);
                                }
                                g_want_mode = next_mode;
                                g_toggle_count++;
                                (void)persist_save(next_mode);
                                write_status_file(&im, sysmode, 1, "c1_saved_reboot_dmm_live");
                                tally_blink(&libs, 3, 100, 100);
                                show_osd_pill(&im, fd_im_ro, reboot_msg, 0xf33fu, 1100);
                            } else {
                                if (is_cur_og && g_dsq_idx != 0u) {
                                    (void)apply_desqueeze_ratio(&libs, &im, g_dsq_idx);
                                }
                                write_status_file(&im, sysmode, 1, "c1_toggle_err");
                            }
                        }
                        toggled_while_held = 1;
                        hold_ticks = 0;
                    }
                }
            } else {
                /* Released C1: short tap (1..5 ticks = 100..500ms) cycles De-Squeeze + AF + IBIS ratio live! */
                if (!toggled_while_held && hold_ticks >= 1u && hold_ticks <= 5u &&
                    g_applied_once &&
                    (g_cur_mode == OG_MODE_OPEN_GATE_4K || g_cur_mode == OG_MODE_OPEN_GATE_4224)) {
                    uint32_t next_dsq = (g_dsq_idx + 1u) % OG_DSQ_COUNT;
                    int drc = apply_desqueeze_ratio(&libs, &im, next_dsq);
                    if (drc == OG_OK) {
                        g_dsq_idx = next_dsq;
                        (void)dsq_save(g_dsq_idx);
                        write_status_file(&im, sysmode, 0, "c1_dsq_cycled");
                        show_osd_pill(&im, fd_im_ro, g_dsq_presets[g_dsq_idx].banner,
                                      (g_dsq_idx == 0u) ? 0xaaafu : 0xfb3fu, 1000);
                    }
                }
                hold_ticks = 0;
                toggled_while_held = 0;
            }

            /* ---- Photo/Playback Physical Trash (0x1f8) 1.5s Hold: Launch Permanent DOOM from SD ---- */
            if (read_del_pressed(fd_im_ro, &im)) {
                uint64_t now_ms = mono_ms();
                if (doom_del_ms == 0ULL) doom_del_ms = now_ms;
                if (!doom_del_held && (now_ms - doom_del_ms) >= OG_USB_SSD_HOLD_MS) {
                    doom_del_held = 1;
                    ovl_rt_close(&ovl_rt);
                    tally_blink(&libs, 2, 80, 80);
                    show_osd_pill_ex(&im, fd_im_ro, "LOADING DOOM...", 0xfb3fu, 600, 0);
                    /* Wait for user to release Trash so DOOM's own 1.5s Trash-exit never triggers on launch */
                    for (int rw = 0; rw < 60 && read_del_pressed(fd_im_ro, &im); rw++) {
                        usleep(50000u);
                    }
                    write_status_file(&im, sysmode, c1_down, "doom_running");
                    char dmsg[48] = {0};
                    int drc = og_doom_stage_and_run(dmsg, sizeof(dmsg));
                    if (drc != 0) {
                        write_status_file(&im, sysmode, c1_down, "doom_not_found");
                        tally_blink(&libs, 4, 70, 70);
                        show_osd_pill_ex(&im, fd_im_ro, dmsg[0] ? dmsg : "NO DOOM ON SD", 0xf33fu, 1400, 0);
                    } else {
                        write_status_file(&im, sysmode, 0, "doom_exited");
                    }
                    /* Debounce Trash release after exiting DOOM */
                    for (int rw = 0; rw < 60 && read_del_pressed(fd_im_ro, &im); rw++) {
                        usleep(50000u);
                    }
                    doom_del_ms = 0ULL;
                }
            } else {
                doom_del_ms = 0ULL;
                doom_del_held = 0;
            }
        } else {
            hold_ticks = 0;
            toggled_while_held = 0;
            doom_del_ms = 0ULL;
            doom_del_held = 0;
        }

        /* ---- Movie-Mode Physical C1 Switch: False Color (short tap) & All 5 Exposure/WB Overlays (hold) ---- */
        if (sysmode == FX3_SYSMODE_MOVIE) {
            int mc1 = read_c1_pressed(fd_im_ro, &im);
            c1_down = mc1;
            if (mc1) {
                if (!mov_c1_held) {
                    mov_c1_ticks++;
                    if (mov_c1_ticks >= OG_MOVIE_C1_HOLD_TICKS) {
                        /* Hold C1 in Movie mode -> cycle all 5 Exposure/WB overlay modes! */
                        uint32_t next_ovl = (g_ovl_mode + 1u) % OG_OVL_COUNT;
                        ovl_rt_close(&ovl_rt);
                        g_ovl_mode = next_ovl;
                        ovl_save(g_ovl_mode);
                        write_status_file(&im, sysmode, 1, "mov_c1_ovl_cycle");
                        show_osd_pill_ex(&im, fd_im_ro, ovl_mode_name(g_ovl_mode),
                                         g_ovl_mode == OG_OVL_OFF ? 0xaaafu :
                                         g_ovl_mode == OG_OVL_FALSE_COLOR ? 0x3f6fu : 0xfb3fu, 500, 0);
                        mov_c1_held = 1;
                        mov_c1_ticks = 0;
                    }
                }
            } else {
                if (!mov_c1_held && mov_c1_ticks >= 1u && mov_c1_ticks <= 8u) {
                    /* Short tap C1 in Movie mode -> INSTANT FALSE COLOR ON/OFF SWITCH! */
                    uint32_t next_ovl = (g_ovl_mode == OG_OVL_OFF) ? OG_OVL_FALSE_COLOR : OG_OVL_OFF;
                    ovl_rt_close(&ovl_rt);
                    g_ovl_mode = next_ovl;
                    ovl_save(g_ovl_mode);
                    write_status_file(&im, sysmode, 0, "mov_c1_fc_switch");
                    show_osd_pill_ex(&im, fd_im_ro, ovl_mode_name(g_ovl_mode),
                                     g_ovl_mode == OG_OVL_FALSE_COLOR ? 0x3f6fu : 0xaaafu, 450, 0);
                }
                mov_c1_ticks = 0;
                mov_c1_held = 0;
            }

            /* ---- Movie-Mode Physical Trash (0x1f8) 1.5s Hold: Arm USB-C 3.0 SSD Slot 2 ---- */
            if (read_del_pressed(fd_im_ro, &im)) {
                uint64_t now_ms = mono_ms();
                if (del_press_ms == 0ULL) del_press_ms = now_ms;
                if (!del_held && (now_ms - del_press_ms) >= OG_USB_SSD_HOLD_MS) {
                    del_held = 1;
                    ovl_rt_close(&ovl_rt);
                    char ssd_msg[48];
                    int s_rc = og_usb_ssd_arm(im.pid, ssd_msg, sizeof(ssd_msg));
                    if (s_rc == 0) {
                        usb_ssd_armed = 1;
                        uint32_t gb = 0;
                        usb_ssd_seen_gb = og_usb_ssd_check_drive(&gb) ? gb : 0u;
                        usb_ssd_poll_ms = mono_ms();
                        write_status_file(&im, sysmode, c1_down, "usb_ssd_armed");
                        tally_blink(&libs, 2, 100, 100);
                        show_osd_pill_ex(&im, fd_im_ro, ssd_msg, 0x3f6fu, 1200, 0);
                    } else {
                        write_status_file(&im, sysmode, c1_down, "usb_ssd_arm_err");
                        tally_blink(&libs, 4, 70, 70);
                        show_osd_pill_ex(&im, fd_im_ro, ssd_msg, 0xf33fu, 1400, 0);
                    }
                }
            } else {
                del_press_ms = 0ULL;
                del_held = 0;
            }

            /* While USB-C SSD Host is armed, notify once whenever a drive enumerates on /dev/sda */
            if (usb_ssd_armed) {
                uint64_t now_ms = mono_ms();
                if (now_ms - usb_ssd_poll_ms >= 1000ULL) {
                    usb_ssd_poll_ms = now_ms;
                    uint32_t cur_gb = 0;
                    if (og_usb_ssd_check_drive(&cur_gb)) {
                        if (usb_ssd_seen_gb == 0u) {
                            usb_ssd_seen_gb = cur_gb;
                            ovl_rt_close(&ovl_rt);
                            char rdy[48];
                            snprintf(rdy, sizeof(rdy), "SSD READY: %u GB", cur_gb);
                            tally_blink(&libs, 2, 90, 90);
                            show_osd_pill_ex(&im, fd_im_ro, rdy, 0x3f6fu, 1200, 0);
                        }
                    } else {
                        usb_ssd_seen_gb = 0u;
                    }
                }
            }

            /* Render live overlay frame if enabled */
            if (g_ovl_mode != OG_OVL_OFF) {
                if (!ovl_rt.active) {
                    if (ovl_rt_open(&ovl_rt, &libs, &im, fd_im_ro) != 0) {
                        /* YUV pool not ready yet (e.g. mid mode-switch); retry next tick */
                        g_ovl_yuv_phys = 0;
                    }
                }
                if (ovl_rt.active) {
                    ovl_rt_render_frame(&ovl_rt, g_ovl_mode);
                }
            } else if (ovl_rt.active) {
                ovl_rt_close(&ovl_rt);
            }
        } else {
            if (ovl_rt.active) {
                ovl_rt_close(&ovl_rt);
                g_ovl_yuv_phys = 0; /* re-validate DMM pool on next Movie-mode entry */
            }
            mov_c1_ticks = 0;
            mov_c1_held = 0;
            del_press_ms = 0ULL;
            del_held = 0;
        }

        if ((tick % 50u) == 0u) {
            write_status_file(&im, sysmode, c1_down, "running");
        }
        tick++;
        usleep((sysmode == FX3_SYSMODE_MOVIE && g_ovl_mode != OG_OVL_OFF) ? OG_OVL_POLL_US : OG_POLL_US);
    }
    ovl_rt_close(&ovl_rt);
    return 0;
}
