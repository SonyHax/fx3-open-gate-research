/* Prototype Sony ILME-FX3 (7.02) permanent open-gate + 3:2 playback plugin (/usr/lib/libopengate.so)
 * Registered in Sony's hardware-proven active im.elf / libIMDB.so boot slot [161] (libtestcmd_scn.so).
 * Includes:
 *   - Full 3:2 Open Gate recording (L5 sensor + L16 outsz + L19v2 HS/S/MP4 headers + S16 LCD/De-Squeeze + I19 S-I 4:2:2)
 *   - Hardware-verified in-camera 3:2 playback (avdec32_fx3_v1: 11 av-cam.bin code words w/ VIPT I-cache flush + 0xbf8e70)
 *   - 3 modes: OFF (0), OPEN_GATE_4K (1 = rec + playback), PLAYBACK_ONLY (2 = stock 60p/120p/S&Q + 3:2 playback)
 *   - SD-card / /setting boot override markers: OPENGATE.OFF (highest priority), OPENGATE.PB, OPENGATE.ON
 * Offline emulation prototype — do not flash until FX3 hardware recovery is verified.
 */
#include <stdint.h>
#include <stddef.h>
#include "build/fx3_sites.h"

/* Result codes */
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
};

enum {
    OG_MODE_OFF           = 0,
    OG_MODE_OPEN_GATE_4K  = 1,
    OG_MODE_PLAYBACK_ONLY = 2,
    OG_MODE_COUNT         = 3,
};

/* Sony FX3 7.02 constants (verified in MAP.md + physical FX3 hardware runs) */
#define FX3_APPFW_NATIVE_MODE_OFF 0x0293019cULL
#define FX3_SYSMODE_MOVIE         3u
#define FX3_KEY_CUSTOM1           0x000000a7   /* UIBIZ_KEY_TACT_CUSTOM (C1) in appFw.so 0x2f8f8d8 */
#define FX3_KEY_SUB_ANY           0x7ffffffeu  /* Wildcard sub_key_code (appFw.so 0x2e4cb3c) */
#define OG_C1_EVENT_TAG           1u
#define OG_C1_POLL_US             100000u      /* 100 ms poll interval */
#define OG_C1_HOLD_TICKS          15u          /* 1.5 s continuous hold required */
#define FX3_AVCAM_PHYS_BASE       0x401000000ULL
#define FX3_AVCAM_KVA             0xffffffc001000000ULL
#define FX3_VIPT_ALIGN            0x200000ULL
#define FX3_PAGE_SIZE             4096ULL
#define FX3_DMM_BUF_SIZE          0x1000u
#define FX3_DMA_LINE              64u
#define OG_PERSIST_MAGIC          0x3346474fu /* 'OGF3' */
#define OG_PERSIST_SCHEMA         2u
#define OG_PERSIST_PATH           "/setting/open_gate.dat"
#define OG_PERSIST_TMP            "/setting/open_gate.dat.tmp"

/* Linux AArch64 open/mmap flags */
#define O_RDONLY      0
#define O_WRONLY      1
#define O_RDWR        2
#define O_CREAT       0x40
#define O_TRUNC       0x200
#define O_SYNC        0x101000
#define PROT_NONE     0
#define PROT_READ     1
#define PROT_WRITE    2
#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_FAILED    ((void *)-1)
#define RTLD_NOW      2
#define OG_ORIG_GV_SO "/usr/lib/libInfraGetVersion.so"

/* External libc / libdl / libpthread symbols provided by im.elf process (hooked in Unicorn) */
extern void *dlopen(const char *filename, int flags);
extern void *dlsym(void *handle, const char *symbol);
extern int open(const char *path, int flags, ...);
extern int close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t pread(int fd, void *buf, uint64_t count, int64_t offset);
extern int64_t pwrite(int fd, const void *buf, uint64_t count, int64_t offset);
extern int fsync(int fd);
extern int rename(const char *oldpath, const char *newpath);
extern void *mmap(void *addr, uint64_t length, int prot, int flags, int fd, int64_t offset);
extern int munmap(void *addr, uint64_t length);
extern int pthread_create(uint64_t *thread, const void *attr, void *(*start_routine)(void *), void *arg);
extern int pthread_detach(uint64_t thread);
extern int usleep(uint32_t usec);

struct og_indctr_state {
    int32_t on;
    int32_t ptn;
    int32_t kind;
    char    str[8];
};

struct og_input_key_list {
    uint32_t key_code;
    uint32_t event_id;
    uint32_t sub_code;
};

struct og_input_event {
    uint32_t event_id;
    uint32_t reserved;
    uint32_t status;
};

typedef uint64_t (*dmm_alloc_fn)(uint32_t size, uint32_t *out_id);
typedef void     (*dmm_free_fn)(uint32_t id);
typedef uint32_t (*sen_dma_fn)(uint32_t dir, uint64_t src, uint64_t dst, uint32_t size);
typedef const volatile uint32_t *(*native_mode_fn)(void);
typedef void    *(*get_inst_fn)(void);
typedef void     (*rel_inst_fn)(void);
typedef int      (*infra_input_key_fn)(void *inst, int key_code, uint32_t *out_data5);
typedef void     (*infra_input_cb_fn)(int cb_id, const struct og_input_event *ev);
typedef int      (*infra_input_set_cb_fn)(void *inst, int *out_cb_id, infra_input_cb_fn cb);
typedef int      (*infra_input_set_list_fn)(void *inst, int cb_id, const struct og_input_key_list *list, int count);
typedef int      (*indctr_set_fn)(void *inst, int led_id, struct og_indctr_state *st);

struct og_persist {
    uint32_t magic;
    uint32_t schema;
    uint32_t mode;
    uint32_t inv_mode;
};

struct og_ctx {
    dmm_alloc_fn dmm_alloc;
    dmm_free_fn  dmm_free;
    sen_dma_fn   sen_dma;
    uint64_t     dmm_phys;
    uint32_t     dmm_id;
    int          dmm_held;
    int          fd_mem_sync;
    int          fd_mem;
    int          fd_self_mem;
    uint8_t     *dmm_map;
    uint64_t     libmpr_base;
    uint64_t     appfw_base;
    uint32_t     cp_cache_line;
    int          cp_cache_valid;
    uint8_t      cp_cache[FX3_DMA_LINE];
};

static uint32_t g_mode = OG_MODE_OFF;
static int      g_last_err = OG_OK;
static uint8_t  g_start_state[FX3_SITE_COUNT];
static uint16_t g_touched[FX3_SITE_COUNT];

static int mem_eq(const uint8_t *a, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static void mem_cp(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) dst[i] = src[i];
}

static int str_contains(const char *line, uint32_t len, const char *needle) {
    uint32_t nlen = 0;
    while (needle[nlen]) nlen++;
    if (nlen == 0 || nlen > len) return 0;
    for (uint32_t i = 0; i + nlen <= len; i++) {
        uint32_t j = 0;
        while (j < nlen && line[i + j] == needle[j]) j++;
        if (j == nlen) return 1;
    }
    return 0;
}

static uint64_t parse_hex(const char *s, uint32_t len, uint32_t *out_next) {
    uint64_t v = 0;
    uint32_t i = 0;
    while (i < len) {
        char c = s[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
        else break;
        v = (v << 4) | d;
        i++;
    }
    if (out_next) *out_next = i;
    return v;
}

static uint64_t read_ctr_el0(void) {
    uint64_t v;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(v));
    return v;
}

static uint32_t load_le32(const uint8_t *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

/* Parse /proc/self/maps (full stream, not just 4KB) to locate offset-0 bases of libmpr.so and appFw.so */
static int find_module_bases(uint64_t *out_libmpr, uint64_t *out_appfw) {
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return OG_ERR_MAPS;

    *out_libmpr = 0;
    *out_appfw = 0;
    char buf[4096];
    char line[512];
    uint32_t llen = 0;
    for (;;) {
        int64_t n = read(fd, buf, sizeof(buf));
        if (n <= 0) break;
        for (int64_t i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n') {
                if (str_contains(line, llen, " 00000000 ")) {
                    uint64_t start = parse_hex(line, llen, NULL);
                    if (*out_libmpr == 0 && str_contains(line, llen, "libmpr.so")) {
                        *out_libmpr = start;
                    }
                    if (*out_appfw == 0 && str_contains(line, llen, "appFw.so")) {
                        *out_appfw = start;
                    }
                }
                llen = 0;
                if (*out_libmpr && *out_appfw) {
                    close(fd);
                    return OG_OK;
                }
            } else if (llen + 1u < sizeof(line)) {
                line[llen++] = c;
            }
        }
    }
    if (llen > 0 && str_contains(line, llen, " 00000000 ")) {
        uint64_t start = parse_hex(line, llen, NULL);
        if (*out_libmpr == 0 && str_contains(line, llen, "libmpr.so")) *out_libmpr = start;
        if (*out_appfw == 0 && str_contains(line, llen, "appFw.so")) *out_appfw = start;
    }
    close(fd);
    return (*out_libmpr && *out_appfw) ? OG_OK : OG_ERR_MAPS;
}

static int file_exists(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

/* Check SD-card / /setting boot override markers.
 * Returns 1 if an override marker matched (*out_mode set), 0 otherwise.
 * Safety order: OPENGATE.OFF > OPENGATE.PB > OPENGATE.ON.
 */
static int check_override(uint32_t *out_mode) {
    static const char *const off_paths[] = {
        "/image_msa/OPENGATE.OFF", "/image_msb/OPENGATE.OFF",
        "/mnt/sd0/OPENGATE.OFF",   "/mnt/sd1/OPENGATE.OFF",
        "/setting/OPENGATE.OFF",
    };
    static const char *const pb_paths[] = {
        "/image_msa/OPENGATE.PB", "/image_msb/OPENGATE.PB",
        "/mnt/sd0/OPENGATE.PB",   "/mnt/sd1/OPENGATE.PB",
        "/setting/OPENGATE.PB",
    };
    static const char *const on_paths[] = {
        "/image_msa/OPENGATE.ON", "/image_msb/OPENGATE.ON",
        "/mnt/sd0/OPENGATE.ON",   "/mnt/sd1/OPENGATE.ON",
        "/setting/OPENGATE.ON",
    };
    for (uint32_t i = 0; i < sizeof(off_paths) / sizeof(off_paths[0]); i++) {
        if (file_exists(off_paths[i])) { *out_mode = OG_MODE_OFF; return 1; }
    }
    for (uint32_t i = 0; i < sizeof(pb_paths) / sizeof(pb_paths[0]); i++) {
        if (file_exists(pb_paths[i])) { *out_mode = OG_MODE_PLAYBACK_ONLY; return 1; }
    }
    for (uint32_t i = 0; i < sizeof(on_paths) / sizeof(on_paths[0]); i++) {
        if (file_exists(on_paths[i])) { *out_mode = OG_MODE_OPEN_GATE_4K; return 1; }
    }
    return 0;
}

static int ctx_open(struct og_ctx *ctx) {
    ctx->dmm_alloc = NULL;
    ctx->dmm_free = NULL;
    ctx->sen_dma = NULL;
    ctx->dmm_phys = 0;
    ctx->dmm_id = 0;
    ctx->dmm_held = 0;
    ctx->fd_mem_sync = -1;
    ctx->fd_mem = -1;
    ctx->fd_self_mem = -1;
    ctx->dmm_map = NULL;
    ctx->libmpr_base = 0;
    ctx->appfw_base = 0;
    ctx->cp_cache_line = 0;
    ctx->cp_cache_valid = 0;

    if (find_module_bases(&ctx->libmpr_base, &ctx->appfw_base) != OG_OK) {
        return OG_ERR_MAPS;
    }
    ctx->dmm_alloc = (dmm_alloc_fn)dlsym(NULL, "_Z9dmm_allocjPj");
    ctx->dmm_free  = (dmm_free_fn)dlsym(NULL, "_Z8dmm_freej");
    ctx->sen_dma   = (sen_dma_fn)dlsym(NULL, "sen_dma_transfer");
    if (!ctx->dmm_alloc || !ctx->dmm_free || !ctx->sen_dma) {
        return OG_ERR_DLSYM;
    }
    ctx->dmm_phys = ctx->dmm_alloc(FX3_DMM_BUF_SIZE, &ctx->dmm_id);
    if (ctx->dmm_phys < 0x400000000ULL || ctx->dmm_phys >= 0x500000000ULL) {
        return OG_ERR_DMM_ALLOC;
    }
    ctx->dmm_held = 1;

    ctx->fd_mem_sync = open("/dev/mem", O_RDWR | O_SYNC);
    if (ctx->fd_mem_sync < 0) return OG_ERR_OPEN;
    void *m = mmap(NULL, FX3_DMM_BUF_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED,
                   ctx->fd_mem_sync, (int64_t)(ctx->dmm_phys & ~0xFFFULL));
    if (m == MAP_FAILED) return OG_ERR_MMAP;
    ctx->dmm_map = (uint8_t *)m + (ctx->dmm_phys & 0xFFFULL);

    ctx->fd_mem = open("/dev/mem", O_RDWR);
    if (ctx->fd_mem < 0) return OG_ERR_OPEN;
    ctx->fd_self_mem = open("/proc/self/mem", O_RDWR);
    if (ctx->fd_self_mem < 0) return OG_ERR_OPEN;
    return OG_OK;
}

static void ctx_close(struct og_ctx *ctx) {
    if (ctx->fd_self_mem >= 0) close(ctx->fd_self_mem);
    if (ctx->fd_mem >= 0) close(ctx->fd_mem);
    if (ctx->dmm_map) {
        munmap((void *)((uintptr_t)ctx->dmm_map & ~(uintptr_t)0xFFFULL), FX3_DMM_BUF_SIZE);
    }
    if (ctx->fd_mem_sync >= 0) close(ctx->fd_mem_sync);
    if (ctx->dmm_held && ctx->dmm_free) {
        ctx->dmm_free(ctx->dmm_id);
    }
    ctx->dmm_held = 0;
}

/* Read/write arbitrary span (<=64B) across 64-byte aligned coprocessor DMA lines */
static int cp_read(struct og_ctx *ctx, uint32_t cp_addr, uint8_t *out, uint32_t len) {
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur = cp_addr + done;
        uint32_t line = cur & ~(FX3_DMA_LINE - 1u);
        uint32_t loff = cur - line;
        uint32_t chunk = FX3_DMA_LINE - loff;
        if (chunk > len - done) chunk = len - done;
        if (!ctx->cp_cache_valid || ctx->cp_cache_line != line) {
            if (ctx->sen_dma(0, (uint64_t)line, ctx->dmm_phys, FX3_DMA_LINE) != 0) {
                ctx->cp_cache_valid = 0;
                return OG_ERR_IO;
            }
            mem_cp(ctx->cp_cache, ctx->dmm_map, FX3_DMA_LINE);
            ctx->cp_cache_line = line;
            ctx->cp_cache_valid = 1;
        }
        mem_cp(out + done, ctx->cp_cache + loff, chunk);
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
        /* Read-modify-write whole 64-byte line; invalidate cache before verify read */
        if (ctx->sen_dma(0, (uint64_t)line, ctx->dmm_phys, FX3_DMA_LINE) != 0) {
            ctx->cp_cache_valid = 0;
            return OG_ERR_IO;
        }
        mem_cp(ctx->dmm_map + loff, data + done, chunk);
        if (ctx->sen_dma(1, ctx->dmm_phys, (uint64_t)line, FX3_DMA_LINE) != 0) {
            ctx->cp_cache_valid = 0;
            return OG_ERR_IO;
        }
        ctx->cp_cache_valid = 0;
        done += chunk;
    }
    return OG_OK;
}

/* Write one 32-bit instruction word in av-cam.bin via VIPT color-aligned mapping + I-cache maintenance */
static int avcam_code_write_verify(struct og_ctx *ctx, uint32_t file_off, const uint8_t *data, uint32_t len) {
    if (len != 4u || (file_off & 3u) != 0u) return OG_ERR_IO;
    uint32_t l1ip = (uint32_t)(read_ctr_el0() >> 14) & 3u;
    if (l1ip < 2u) return OG_ERR_ICACHE; /* Require VIPT (2) or PIPT (3) */

    uint64_t page = (uint64_t)file_off & ~(FX3_PAGE_SIZE - 1ULL);
    uint64_t poff = (uint64_t)file_off - page;
    void *res = mmap(NULL, FX3_VIPT_ALIGN + FX3_PAGE_SIZE, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (res == MAP_FAILED) return OG_ERR_MMAP;

    uint64_t want = (FX3_AVCAM_KVA + page) & (FX3_VIPT_ALIGN - 1ULL);
    uint64_t va = (uint64_t)(uintptr_t)res + ((want - (uint64_t)(uintptr_t)res) & (FX3_VIPT_ALIGN - 1ULL));
    void *m = mmap((void *)(uintptr_t)va, FX3_PAGE_SIZE, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_FIXED, ctx->fd_mem, (int64_t)(FX3_AVCAM_PHYS_BASE + page));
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
    int64_t r = pread(ctx->fd_mem, kv, 4, (int64_t)(FX3_AVCAM_PHYS_BASE + file_off));
    if (r != 4 || !mem_eq(kv, data, 4)) return OG_ERR_IO;
    return OG_OK;
}

static int dom_read(struct og_ctx *ctx, uint8_t dom, uint32_t addr, uint8_t *out, uint32_t len) {
    if (dom == DOM_CP || dom == DOM_CP_STORED) {
        return cp_read(ctx, addr, out, len);
    } else if (dom == DOM_AVCAM || dom == DOM_AVCAM_CODE) {
        int64_t r = pread(ctx->fd_mem, out, len, (int64_t)(FX3_AVCAM_PHYS_BASE + addr));
        return (r == (int64_t)len) ? OG_OK : OG_ERR_IO;
    } else if (dom == DOM_LIBMPR) {
        int64_t r = pread(ctx->fd_self_mem, out, len, (int64_t)(ctx->libmpr_base + addr));
        return (r == (int64_t)len) ? OG_OK : OG_ERR_IO;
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
        /* Write via cached mmap of /dev/mem (matches readcheck.c L19/I19 kernel-coherent path) */
        uint64_t start = FX3_AVCAM_PHYS_BASE + (uint64_t)addr;
        uint64_t page = start & ~(FX3_PAGE_SIZE - 1ULL);
        uint64_t end_p = (start + (uint64_t)len + FX3_PAGE_SIZE - 1ULL) & ~(FX3_PAGE_SIZE - 1ULL);
        uint64_t map_len = end_p - page;
        void *m = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, ctx->fd_mem, (int64_t)page);
        if (m == MAP_FAILED) return OG_ERR_MMAP;
        mem_cp((uint8_t *)m + (start - page), data, len);
        __asm__ volatile("dsb ish" ::: "memory");
        munmap(m, map_len);
        rc = OG_OK;
    } else if (dom == DOM_LIBMPR) {
        int64_t w = pwrite(ctx->fd_self_mem, data, len, (int64_t)(ctx->libmpr_base + addr));
        rc = (w == (int64_t)len) ? OG_OK : OG_ERR_IO;
    } else {
        return OG_ERR_IO;
    }
    if (rc != OG_OK) return rc;

    uint8_t check[64];
    rc = dom_read(ctx, dom, addr, check, len);
    if (rc != OG_OK) return rc;
    return mem_eq(check, data, len) ? OG_OK : OG_ERR_IO;
}

static uint8_t want_site_on(uint32_t target_mode, uint8_t grp) {
    if (target_mode == OG_MODE_OPEN_GATE_4K) return 1u;
    if (target_mode == OG_MODE_PLAYBACK_ONLY) return (grp == GRP_PB) ? 1u : 0u;
    return 0u;
}

static int persist_load(uint32_t *out_mode) {
    *out_mode = OG_MODE_OFF;
    int fd = open(OG_PERSIST_PATH, O_RDONLY);
    if (fd < 0) return OG_OK; /* absent => stock OFF */
    struct og_persist rec;
    int64_t r = read(fd, &rec, sizeof(rec));
    close(fd);
    if (r == (int64_t)sizeof(rec) &&
        rec.magic == OG_PERSIST_MAGIC &&
        (rec.schema == OG_PERSIST_SCHEMA || rec.schema == 1u) &&
        rec.inv_mode == ~rec.mode &&
        rec.mode < OG_MODE_COUNT) {
        *out_mode = rec.mode;
    }
    return OG_OK;
}

static int persist_save(uint32_t mode) {
    struct og_persist rec;
    rec.magic = OG_PERSIST_MAGIC;
    rec.schema = OG_PERSIST_SCHEMA;
    rec.mode = mode;
    rec.inv_mode = ~mode;

    int fd = open(OG_PERSIST_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return OG_ERR_PERSIST;
    int64_t w = pwrite(fd, &rec, sizeof(rec), 0);
    int f = fsync(fd);
    close(fd);
    if (w != (int64_t)sizeof(rec) || f != 0) return OG_ERR_PERSIST;
    return (rename(OG_PERSIST_TMP, OG_PERSIST_PATH) == 0) ? OG_OK : OG_ERR_PERSIST;
}

static int reconcile(uint32_t target_mode) {
    if (target_mode >= OG_MODE_COUNT) return OG_ERR_BAD_MODE;

    struct og_ctx ctx;
    int rc = ctx_open(&ctx);
    if (rc != OG_OK) {
        ctx_close(&ctx);
        return rc;
    }

    /* Safety gate: call real FX3 appFw.so native_mode() (0x0293019c). Refuse in Movie mode (3). */
    native_mode_fn get_mode = (native_mode_fn)(uintptr_t)(ctx.appfw_base + FX3_APPFW_NATIVE_MODE_OFF);
    const volatile uint32_t *sysmode = get_mode();
    if (!sysmode || *sysmode == FX3_SYSMODE_MOVIE) {
        ctx_close(&ctx);
        return OG_ERR_IN_MOVIE;
    }

    uint8_t cur[64];

    /* Phase 1a: verify all 38 guards hold exact stock bytes */
    for (uint32_t i = 0; i < FX3_GUARD_COUNT; i++) {
        const struct fx3_guard *g = &FX3_GUARDS[i];
        rc = dom_read(&ctx, g->dom, g->addr, cur, g->len);
        if (rc != OG_OK) { ctx_close(&ctx); return rc; }
        if (!mem_eq(cur, FX3_POOL + g->off, g->len)) {
            ctx_close(&ctx);
            return OG_ERR_FOREIGN;
        }
    }

    /* Phase 1b: verify all 598 sites hold either stock (0) or target (1) */
    for (uint32_t i = 0; i < FX3_SITE_COUNT; i++) {
        const struct fx3_site *s = &FX3_SITES[i];
        rc = dom_read(&ctx, s->dom, s->addr, cur, s->len);
        if (rc != OG_OK) { ctx_close(&ctx); return rc; }
        if (mem_eq(cur, FX3_POOL + s->old_off, s->len)) {
            g_start_state[i] = 0;
        } else if (mem_eq(cur, FX3_POOL + s->new_off, s->len)) {
            g_start_state[i] = 1;
        } else {
            ctx_close(&ctx);
            return OG_ERR_FOREIGN;
        }
    }

    /* Phase 2: apply sites that differ from desired state.
     * Forward order when turning playback ON ensures code words precede 0xbf8e70 data;
     * reverse order when turning playback OFF ensures 0xbf8e70 data precedes code words.
     */
    int turning_pb_off = (target_mode == OG_MODE_OFF);
    uint32_t n_touched = 0;
    for (uint32_t step = 0; step < FX3_SITE_COUNT; step++) {
        uint32_t idx = turning_pb_off ? (FX3_SITE_COUNT - 1u - step) : step;
        const struct fx3_site *s = &FX3_SITES[idx];
        uint8_t desired = want_site_on(target_mode, s->grp);
        if (g_start_state[idx] == desired) continue;
        const uint8_t *want = FX3_POOL + (desired ? s->new_off : s->old_off);
        rc = dom_write_verify(&ctx, s->dom, s->addr, want, s->len);
        if (rc != OG_OK) {
            /* Phase 3: automatic rollback of every touched site in reverse order */
            int undo_ok = 1;
            for (int32_t k = (int32_t)n_touched - 1; k >= 0; k--) {
                uint32_t tidx = g_touched[k];
                const struct fx3_site *ts = &FX3_SITES[tidx];
                const uint8_t *orig = FX3_POOL + (g_start_state[tidx] ? ts->new_off : ts->old_off);
                if (dom_write_verify(&ctx, ts->dom, ts->addr, orig, ts->len) != OG_OK) {
                    undo_ok = 0;
                }
            }
            ctx_close(&ctx);
            return undo_ok ? rc : OG_ERR_ROLLBACK_FAILED;
        }
        g_touched[n_touched++] = (uint16_t)idx;
    }

    ctx_close(&ctx);
    g_mode = target_mode;
    return OG_OK;
}

static uint32_t resolve_boot_mode(void) {
    uint32_t target = OG_MODE_OFF;
    if (check_override(&target)) return target;
    persist_load(&target);
    return target;
}

/* Public Sony libIMDB.so slot [51] (id=0x32f) passthrough + control ABI.
 * Live /proc/snsc_boot_time on FX3 7.02 confirmed 32f_GetVersion_res executes at 400.811 ms
 * on every warm boot, and GetVersion_init executes on every cold boot.
 * Stock /usr/lib/libInfraGetVersion.so stays untouched on disk and is forwarded 100%.
 */
typedef int (*gv_fn)(void);
static void *g_orig_gv_handle = NULL;
static volatile int g_worker_active = 0;
static volatile int g_watcher_started = 0;
static volatile int g_c1_cb_registered = 0;
static volatile int g_c1_event_down = 0;
static int      g_c1_cb_id = -1;
static uint32_t g_c1_hold_ticks = 0;
static int      g_c1_wait_release = 0;

/* Hardware-verified FX3 red REC/Tally LED IDs via CIFInfraIndctr::SetState (libObj.so):
 *   0x6a (front tally/self-timer), 0x83 (rear tally), 0x67 (top REC button ring), 0xd2 (tally).
 *   Leaves Power LED (0x64) and Media Access LED (0x77) untouched.
 */
static void tally_set(uint8_t state) {
    get_inst_fn   get_inst = (get_inst_fn)dlsym(NULL, "_ZN14CIFInfraIndctr11GetInstanceEv");
    rel_inst_fn   rel_inst = (rel_inst_fn)dlsym(NULL, "_ZN14CIFInfraIndctr15ReleaseInstanceEv");
    indctr_set_fn set_st   = (indctr_set_fn)dlsym(NULL, "_ZN14CIFInfraIndctr8SetStateEiRN11InfraIndctr6TStateE");
    if (!get_inst || !set_st) return;
    void *inst = get_inst();
    if (!inst) return;
    static const int tally_leds[4] = { 0x6a, 0x83, 0x67, 0xd2 };
    struct og_indctr_state st = { (int32_t)state, -1, -1, {0} };
    for (uint32_t i = 0; i < 4u; i++) {
        set_st(inst, tally_leds[i], &st);
    }
    if (rel_inst) rel_inst();
}

/* Blink FX3 red REC/Tally lamps for on-set confirmation:
 *   OPEN_GATE_4K (1):  3 quick blinks (120 ms on / 120 ms off)
 *   PLAYBACK_ONLY (2): 1 long blink   (500 ms on)
 *   error:             5 rapid blinks (60 ms on / 60 ms off)
 */
static void tally_confirm(int ok, uint32_t mode) {
    if (!ok) {
        for (uint32_t i = 0; i < 5u; i++) {
            tally_set(1u); usleep(60000u);
            tally_set(0u); usleep(60000u);
        }
        return;
    }
    if (mode == OG_MODE_OPEN_GATE_4K) {
        for (uint32_t i = 0; i < 3u; i++) {
            tally_set(1u); usleep(120000u);
            tally_set(0u); usleep(120000u);
        }
    } else {
        tally_set(1u); usleep(500000u);
        tally_set(0u);
    }
}

static void og_c1_input_callback(int cb_id, const struct og_input_event *ev) {
    (void)cb_id;
    if (!ev) return;
    if (ev->event_id == OG_C1_EVENT_TAG) {
        __atomic_store_n(&g_c1_event_down, (ev->status != 0u) ? 1 : 0, __ATOMIC_RELEASE);
    }
}

static void ensure_c1_callback_registered(void) {
    if (__atomic_load_n(&g_c1_cb_registered, __ATOMIC_ACQUIRE) != 0) return;
    get_inst_fn             get_inst = (get_inst_fn)dlsym(NULL, "_ZN10InfraInput11GetInstanceEv");
    infra_input_set_cb_fn   set_cb   = (infra_input_set_cb_fn)dlsym(NULL, "_ZN10InfraInput11SetCallbackEPiPFviP16_InfraInputEventE");
    infra_input_set_list_fn set_list = (infra_input_set_list_fn)dlsym(NULL, "_ZN10InfraInput15SetEventKeyListEiP18_InfraInputKeyListi");
    if (!get_inst || !set_cb || !set_list) return;
    void *inst = get_inst();
    if (!inst) return;
    int id = -1;
    if (set_cb(inst, &id, og_c1_input_callback) != 0 && id >= 0) {
        struct og_input_key_list kl = { FX3_KEY_CUSTOM1, OG_C1_EVENT_TAG, FX3_KEY_SUB_ANY };
        set_list(inst, id, &kl, 1);
        g_c1_cb_id = id;
        __atomic_store_n(&g_c1_cb_registered, 1, __ATOMIC_RELEASE);
    }
}

/* Read current physical pressed state of Custom Button 1 (0x000000a7):
 * Primary: event-driven InfraInput::SetCallback subscription (works for tactile buttons).
 * Fallback: lock-free InfraInput::GetPhyKeyStatusCache if populated.
 */
static int read_c1_pressed(void) {
    ensure_c1_callback_registered();
    if (__atomic_load_n(&g_c1_event_down, __ATOMIC_ACQUIRE) != 0) return 1;
    get_inst_fn        get_inst = (get_inst_fn)dlsym(NULL, "_ZN10InfraInput11GetInstanceEv");
    infra_input_key_fn get_key  = (infra_input_key_fn)dlsym(NULL, "_ZN10InfraInput20GetPhyKeyStatusCacheEiP21_InfraInputPhyKeyData");
    if (!get_inst || !get_key) return 0;
    void *inst = get_inst();
    if (!inst) return 0;
    uint32_t data[5] = {0, 0, 0, 0, 0};
    int st = get_key(inst, FX3_KEY_CUSTOM1, data);
    if (st == 0x7fffffff) return 0;
    return (data[2] != 0u || st == 1) ? 1 : 0;
}

static int is_photo_mode_now(void) {
    uint64_t libmpr_base = 0, appfw_base = 0;
    if (find_module_bases(&libmpr_base, &appfw_base) != OG_OK) return 0;
    native_mode_fn get_mode = (native_mode_fn)(uintptr_t)(appfw_base + FX3_APPFW_NATIVE_MODE_OFF);
    const volatile uint32_t *sysmode = get_mode();
    return (sysmode && *sysmode != FX3_SYSMODE_MOVIE) ? 1 : 0;
}

/* One 100 ms tick of the C1 hold state machine (exported for deterministic Unicorn verification).
 * Returns: 0 = no toggle, 1 = toggled to OPEN_GATE_4K, 2 = toggled to PLAYBACK_ONLY, <0 = toggle error.
 */
__attribute__((visibility("default")))
int og_c1_poll_step(void) {
    if (__atomic_load_n(&g_worker_active, __ATOMIC_ACQUIRE) != 0) {
        g_c1_hold_ticks = 0;
        return 0;
    }
    int pressed = read_c1_pressed();
    if (!pressed) {
        g_c1_hold_ticks = 0;
        g_c1_wait_release = 0;
        return 0;
    }
    if (g_c1_wait_release) return 0;
    if (!is_photo_mode_now()) {
        /* Never toggle in Movie mode; let C1 keep its normal Movie function */
        g_c1_hold_ticks = 0;
        return 0;
    }
    g_c1_hold_ticks++;
    if (g_c1_hold_ticks < OG_C1_HOLD_TICKS) return 0;

    /* 1.5 s continuous C1 hold in Photo mode -> toggle OPEN_GATE_4K <-> PLAYBACK_ONLY */
    g_c1_wait_release = 1;
    g_c1_hold_ticks = 0;
    uint32_t next_mode = (g_mode == OG_MODE_OPEN_GATE_4K) ? OG_MODE_PLAYBACK_ONLY : OG_MODE_OPEN_GATE_4K;
    int rc = reconcile(next_mode);
    if (rc == OG_OK) {
        int prc = persist_save(next_mode);
        g_last_err = prc;
        tally_confirm(1, next_mode);
        return (int)next_mode;
    }
    g_last_err = rc;
    tally_confirm(0, 0);
    return rc;
}

static void *og_c1_watcher_thread(void *arg) {
    (void)arg;
    for (;;) {
        usleep(OG_C1_POLL_US);
        og_c1_poll_step();
    }
    return NULL;
}

static void og_start_c1_watcher_once(void) {
    if (__atomic_exchange_n(&g_watcher_started, 1, __ATOMIC_ACQ_REL) != 0) {
        return;
    }
    uint64_t tid = 0;
    if (pthread_create(&tid, NULL, og_c1_watcher_thread, NULL) == 0) {
        pthread_detach(tid);
    } else {
        __atomic_store_n(&g_watcher_started, 0, __ATOMIC_RELEASE);
    }
}

static int forward_gv(const char *sym) {
    if (!g_orig_gv_handle) {
        g_orig_gv_handle = dlopen(OG_ORIG_GV_SO, RTLD_NOW);
    }
    if (!g_orig_gv_handle) return 0;
    gv_fn fn = (gv_fn)dlsym(g_orig_gv_handle, sym);
    return fn ? fn() : 0;
}

static void *og_boot_worker(void *arg) {
    (void)arg;
    uint32_t target = resolve_boot_mode();
    if (target == OG_MODE_OFF && g_mode == OG_MODE_OFF) {
        g_last_err = OG_OK;
        __atomic_store_n(&g_worker_active, 0, __ATOMIC_RELEASE);
        return NULL;
    }
    /* Poll up to 8s (32 x 250ms) for appFw.so, libmpr.so, libsencore.so, CP & av-cam to finish resuming */
    int rc = OG_ERR_MAPS;
    for (uint32_t attempt = 0; attempt < 32u; attempt++) {
        rc = reconcile(target);
        if (rc == OG_OK || rc == OG_ERR_FOREIGN || rc == OG_ERR_ICACHE || rc == OG_ERR_IN_MOVIE) {
            break;
        }
        usleep(250000u);
    }
    g_last_err = rc;
    __atomic_store_n(&g_worker_active, 0, __ATOMIC_RELEASE);
    return NULL;
}

static void og_spawn_boot_worker(void) {
    og_start_c1_watcher_once();
    if (__atomic_exchange_n(&g_worker_active, 1, __ATOMIC_ACQ_REL) != 0) {
        return;
    }
    uint64_t tid = 0;
    if (pthread_create(&tid, NULL, og_boot_worker, NULL) == 0) {
        pthread_detach(tid);
    } else {
        __atomic_store_n(&g_worker_active, 0, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
int GetVersion_init(void) {
    int rc = forward_gv("GetVersion_init");
    og_spawn_boot_worker();
    return rc;
}

__attribute__((visibility("default")))
int GetVersion_res(void) {
    int rc = forward_gv("GetVersion_res");
    og_spawn_boot_worker();
    return rc;
}

__attribute__((visibility("default")))
int GetVersion_sus(void) {
    return forward_gv("GetVersion_sus");
}

__attribute__((visibility("default")))
int GetVersion_exit(void) {
    return forward_gv("GetVersion_exit");
}

__attribute__((visibility("default")))
int og_init(void) {
    uint32_t target = resolve_boot_mode();
    if (target == OG_MODE_OFF && g_mode == OG_MODE_OFF) {
        g_last_err = OG_OK;
        return OG_OK;
    }
    int rc = reconcile(target);
    g_last_err = rc;
    return rc;
}

__attribute__((visibility("default")))
int og_resume(void) {
    uint32_t target = resolve_boot_mode();
    if (target == OG_MODE_OFF && g_mode == OG_MODE_OFF) {
        g_last_err = OG_OK;
        return OG_OK;
    }
    int rc = reconcile(target);
    g_last_err = rc;
    return rc;
}

__attribute__((visibility("default")))
int og_suspend(void) { return OG_OK; }

__attribute__((visibility("default")))
int og_exit(void) { return OG_OK; }

__attribute__((visibility("default")))
int og_inact(void) { return OG_OK; }

__attribute__((visibility("default")))
int og_act(void) { return OG_OK; }

__attribute__((visibility("default")))
int og_select(uint32_t mode) {
    if (mode >= OG_MODE_COUNT) {
        g_last_err = OG_ERR_BAD_MODE;
        return OG_ERR_BAD_MODE;
    }
    int rc = reconcile(mode);
    if (rc != OG_OK) {
        g_last_err = rc;
        return rc;
    }
    rc = persist_save(mode);
    g_last_err = rc;
    return rc;
}

__attribute__((visibility("default")))
uint32_t og_selected(void) {
    return g_mode;
}

__attribute__((visibility("default")))
int og_get_last_error(void) {
    return g_last_err;
}
