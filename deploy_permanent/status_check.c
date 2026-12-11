/* Read-only FX3 7.02 Full 598+321-Site + CP DMM Audit & Status Diagnostic (0 flash writes, 0 RAM writes).
 * Audits:
 *   - /tmp_wbshd/opengated_status.txt, /setting/open_gate.dat, /setting/open_gate_dsq.dat
 *   - All 38 FX3 guards + all 598 FX3_SITES (CP + av-cam.bin + libmpr.so)
 *   - Coprocessor DMM layout 0x2a + live 0x3f1 count + CP_OUTSZ (0x13c31c0..cf)
 *   - All 321 N4224_SITES (av-cam.bin + libmpr.so)
 *   - Live av-cam.bin sentinel/clip/unit3/desc112/desc4/avdec words
 */
#include <stdint.h>
#include <stddef.h>
#include "../emu/build/fx3_sites.h"
#include "../ram_experiments/native4224_sites.h"

#define RESULT_PATH "/tmp_wbshd/readcheck_result.txt"
#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_SYNC      0x101000
#define F_NEW       (O_WRONLY | O_CREAT | O_EXCL)
#define PROT_READ   1
#define PROT_WRITE  2
#define MAP_SHARED  0x01
#define MAP_FAILED  ((void *)-1)
#define RTLD_DEFAULT ((void *)0)

#define FX3_APPFW_SYSMODE_OFF 0x08226d90ULL
#define FX3_AVCAM_PHYS_BASE   0x401000000ULL
#define FX3_DMA_LINE          64u
#define FX3_DMM_BUF_SIZE      0x1000u

#define CP_DMM_G_UNITS        0x013f8b30U
#define CP_DMM_N_OBJ          0x580U
#define CP_DMM_OBJ_SZ         0x50U
#define CP_DMM_LAYOUT_IDX_TBL 0x01f7d968U
#define CP_DMM_LAYOUT_HDR_TBL 0x01da7968U
#define CP_DMM_KEY_PARENT     0x39U
#define CP_DMM_KEY_4K_OUT     0x3f1U
#define CP_DMM_SZ_STOCK       0x00ca8000U
#define CP_DMM_SZ_4224        0x00e90000U
#define CP_OUTSZ_GUARD0       0x013c31c0U

extern int     open(const char *path, int flags, ...);
extern int     close(int fd);
extern int64_t read(int fd, void *buf, uint64_t count);
extern int64_t write(int fd, const void *buf, uint64_t count);
extern int64_t pread(int fd, void *buf, uint64_t count, int64_t offset);
extern void   *mmap(void *addr, uint64_t length, int prot, int flags, int fd, int64_t offset);
extern int     munmap(void *addr, uint64_t length);
extern void   *dlsym(void *handle, const char *symbol);

typedef uint64_t (*dmm_alloc_fn)(uint32_t size, uint32_t *out_id);
typedef void     (*dmm_free_fn)(uint32_t id);
typedef uint32_t (*sen_dma_fn)(uint32_t dir, uint64_t src, uint64_t dst, uint32_t size);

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
static void out_hex(uint64_t v) {
    static const char H[] = "0123456789abcdef";
    char b[20]; int i = 0;
    out_s("0x");
    if (v == 0) { out_raw("0", 1); return; }
    while (v > 0) { b[i++] = H[v & 0xf]; v >>= 4; }
    while (i > 0) out_raw(&b[--i], 1);
}
static void out_hex_bytes(const uint8_t *p, uint64_t n) {
    static const char H[] = "0123456789abcdef";
    char b[2];
    for (uint64_t i = 0; i < n; i++) {
        b[0] = H[(p[i] >> 4) & 0xfu];
        b[1] = H[p[i] & 0xfu];
        out_raw(b, 2);
    }
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static int mem_eq(const uint8_t *a, const uint8_t *b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) if (a[i] != b[i]) return 0;
    return 1;
}
static void mem_cp(uint8_t *d, const uint8_t *s, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) d[i] = s[i];
}
static int str_contains(const char *hay, uint32_t hlen, const char *needle) {
    uint32_t nlen = 0; while (needle[nlen]) nlen++;
    if (nlen == 0 || nlen > hlen) return 0;
    for (uint32_t i = 0; i + nlen <= hlen; i++) {
        uint32_t j = 0;
        while (j < nlen && hay[i + j] == needle[j]) j++;
        if (j == nlen) return 1;
    }
    return 0;
}
static uint64_t find_map_base(const char *soname) {
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return 0;
    char buf[4096], line[512];
    uint32_t lp = 0;
    uint64_t found = 0;
    for (;;) {
        int64_t r = read(fd, buf, sizeof(buf));
        if (r <= 0) break;
        for (int64_t i = 0; i < r; i++) {
            char c = buf[i];
            if (c == '\n') {
                if (str_contains(line, lp, " 00000000 ") && str_contains(line, lp, soname)) {
                    uint64_t v = 0;
                    for (uint32_t k = 0; k < lp && line[k] != '-'; k++) {
                        char ch = line[k];
                        uint64_t d = (ch >= '0' && ch <= '9') ? (uint64_t)(ch - '0') :
                                     (ch >= 'a' && ch <= 'f') ? (uint64_t)(ch - 'a' + 10) :
                                     (ch >= 'A' && ch <= 'F') ? (uint64_t)(ch - 'A' + 10) : 99;
                        if (d > 15) break;
                        v = (v << 4) | d;
                    }
                    found = v;
                    break;
                }
                lp = 0;
            } else if (lp + 1 < sizeof(line)) {
                line[lp++] = c;
            }
        }
        if (found) break;
    }
    close(fd);
    return found;
}

static void dump_file(const char *label, const char *path, uint64_t max_bytes) {
    out_s("--- "); out_s(label); out_s(" ("); out_s(path); out_s(") ---\n");
    int fd = open(path, O_RDONLY);
    if (fd < 0) { out_s("(not found)\n"); return; }
    char buf[512];
    uint64_t left = max_bytes;
    while (left > 0) {
        uint64_t chunk = (left < sizeof(buf)) ? left : sizeof(buf);
        int64_t n = read(fd, buf, chunk);
        if (n <= 0) break;
        out_raw(buf, (uint64_t)n);
        left -= (uint64_t)n;
    }
    close(fd);
    out_s("\n");
}
static void dump_file_hex(const char *label, const char *path) {
    out_s(label); out_s("=");
    int fd = open(path, O_RDONLY);
    if (fd < 0) { out_s("(none)\n"); return; }
    uint8_t buf[64];
    int64_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) { out_s("(empty)\n"); return; }
    out_hex_bytes(buf, (uint64_t)n);
    out_s("\n");
}

struct audit_ctx {
    dmm_alloc_fn dmm_alloc;
    dmm_free_fn  dmm_free;
    sen_dma_fn   sen_dma;
    uint32_t     dmm_id;
    uint64_t     dmm_phys;
    void        *dmm_map_base;
    uint32_t     dmm_map_len;
    uint8_t     *dmm_map;
    int          fd_mem_sync;
    int          fd_mem;
    int          fd_selfmem;
    uint64_t     libmpr_base;
    uint32_t     cp_line;
    int          cp_valid;
    uint8_t      cp_buf[FX3_DMA_LINE];
};

static int cp_read_cached(struct audit_ctx *c, uint32_t addr, uint8_t *out, uint32_t len) {
    uint32_t done = 0;
    while (done < len) {
        uint32_t cur = addr + done;
        uint32_t line = cur & ~(FX3_DMA_LINE - 1u);
        uint32_t loff = cur - line;
        uint32_t chunk = FX3_DMA_LINE - loff;
        if (chunk > len - done) chunk = len - done;
        if (!c->cp_valid || c->cp_line != line) {
            if (c->sen_dma(0u, (uint64_t)line, c->dmm_phys, FX3_DMA_LINE) != 0u) return -1;
            __asm__ volatile("dsb sy" ::: "memory");
            mem_cp(c->cp_buf, c->dmm_map, FX3_DMA_LINE);
            c->cp_line = line;
            c->cp_valid = 1;
        }
        mem_cp(out + done, c->cp_buf + loff, chunk);
        done += chunk;
    }
    return 0;
}

static int dom_read_ro(struct audit_ctx *c, uint8_t dom, uint32_t addr, uint8_t *out, uint32_t len) {
    if (dom == DOM_CP || dom == DOM_CP_STORED) return cp_read_cached(c, addr, out, len);
    if (dom == DOM_AVCAM || dom == DOM_AVCAM_CODE)
        return (pread(c->fd_mem, out, len, (int64_t)(FX3_AVCAM_PHYS_BASE + addr)) == (int64_t)len) ? 0 : -1;
    if (dom == DOM_LIBMPR)
        return (pread(c->fd_selfmem, out, len, (int64_t)(c->libmpr_base + addr)) == (int64_t)len) ? 0 : -1;
    return -1;
}

static void run_status(void) {
    int fd = open(RESULT_PATH, F_NEW, 0600);
    if (fd < 0) return;
    g_fd = fd;
    g_tot = 0;

    out_s("readcheck 1 level 95\neuid 0\n");
    out_s("== FX3 7.02 Full Read-Only Status + 598+321-Site Audit ==\n");
    dump_file("opengated_status", "/tmp_wbshd/opengated_status.txt", 2048);
    dump_file_hex("open_gate.dat", "/setting/open_gate.dat");
    dump_file_hex("open_gate_dsq.dat", "/setting/open_gate_dsq.dat");

    uint64_t appfw = find_map_base("appFw.so");
    uint64_t libmpr = find_map_base("libmpr.so");
    out_s("im_maps: appfw="); out_hex(appfw); out_s(" libmpr="); out_hex(libmpr);
    if (appfw) {
        uint32_t sm = *(const volatile uint32_t *)(uintptr_t)(appfw + FX3_APPFW_SYSMODE_OFF);
        out_s(" sysmode="); out_dec((int64_t)sm);
    }
    out_s("\n");

    struct audit_ctx c;
    for (uint64_t i = 0; i < sizeof(c); i++) ((uint8_t *)&c)[i] = 0;
    c.fd_mem_sync = -1; c.fd_mem = -1; c.fd_selfmem = -1;
    c.libmpr_base = libmpr;
    c.dmm_alloc = (dmm_alloc_fn)dlsym(RTLD_DEFAULT, "_Z9dmm_allocjPj");
    c.dmm_free  = (dmm_free_fn)dlsym(RTLD_DEFAULT, "_Z8dmm_freej");
    c.sen_dma   = (sen_dma_fn)dlsym(RTLD_DEFAULT, "sen_dma_transfer");
    c.fd_mem = open("/dev/mem", O_RDONLY);
    c.fd_selfmem = open("/proc/self/mem", O_RDONLY);
    if (c.dmm_alloc && c.dmm_free && c.sen_dma) {
        c.dmm_phys = c.dmm_alloc(FX3_DMM_BUF_SIZE, &c.dmm_id);
        c.fd_mem_sync = open("/dev/mem", O_RDWR | O_SYNC);
        if (c.dmm_phys && c.fd_mem_sync >= 0) {
            uint64_t page = c.dmm_phys & ~0xfffULL;
            uint64_t off  = c.dmm_phys - page;
            c.dmm_map_len = (uint32_t)((off + FX3_DMM_BUF_SIZE + 0xfffULL) & ~0xfffULL);
            void *m = mmap(NULL, c.dmm_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, c.fd_mem_sync, (int64_t)page);
            if (m != MAP_FAILED) { c.dmm_map_base = m; c.dmm_map = (uint8_t *)m + off; }
        }
    }

    if (c.fd_mem >= 0) {
        uint8_t b16[16];
        out_s("--- live av-cam.bin RAM (base=0x401000000) ---\n");
        if (pread(c.fd_mem, b16, 4, (int64_t)(FX3_AVCAM_PHYS_BASE + 0xbf8e70u)) == 4) {
            out_s("  bf8e70="); out_hex(rd32(b16)); out_s("\n");
        }
        if (pread(c.fd_mem, b16, 12, (int64_t)(FX3_AVCAM_PHYS_BASE + 0x393370u)) == 12) {
            out_s("  clip_393370: w="); out_dec(rd32(b16)); out_s(" h="); out_dec(rd32(b16+4));
            out_s(" cls="); out_dec(rd32(b16+8)); out_s("\n");
        }
        if (pread(c.fd_mem, b16, 16, (int64_t)(FX3_AVCAM_PHYS_BASE + 0x395098u)) == 16) {
            out_s("  unit3_395098: "); out_hex(rd32(b16)); out_s(" "); out_hex(rd32(b16+4));
            out_s(" "); out_hex(rd32(b16+8)); out_s(" "); out_hex(rd32(b16+12)); out_s("\n");
        }
    }

    if (c.dmm_map && c.fd_mem >= 0 && c.fd_selfmem >= 0 && libmpr) {
        /* 1. CP outsz + layout 0x2a */
        uint8_t outsz[16], b2[2], hdr[80], recs[9 * 20];
        if (cp_read_cached(&c, CP_OUTSZ_GUARD0, outsz, 16) == 0) {
            out_s("cp_outsz 0x13c31c0: "); out_hex_bytes(outsz, 16);
            out_s(" (w="); out_dec(rd16(outsz + 8)); out_s(" h="); out_dec(rd16(outsz + 10)); out_s(")\n");
        }
        if (cp_read_cached(&c, CP_DMM_LAYOUT_IDX_TBL + 0x2aU * 2U, b2, 2) == 0) {
            uint16_t idx2a = rd16(b2);
            if (cp_read_cached(&c, CP_DMM_LAYOUT_HDR_TBL + (uint32_t)idx2a * 0x50U, hdr, sizeof(hdr)) == 0) {
                uint32_t child2a = rd32(hdr);
                out_s("layout 0x2a: child="); out_hex(child2a); out_s(" parent="); out_hex(rd32(hdr+8));
                out_s(" lid="); out_hex(rd32(hdr+12)); out_s("\n");
                if (child2a >= 0x01000000U && child2a < 0x10000000U &&
                    cp_read_cached(&c, child2a, recs, sizeof(recs)) == 0) {
                    out_s("  r0.sz="); out_hex(rd32(recs + 12));
                    out_s(" r6.sz="); out_hex(rd32(recs + 6*20 + 12));
                    out_s(" r7.key="); out_hex(rd32(recs + 7*20 + 8));
                    out_s(" r7.sz="); out_hex(rd32(recs + 7*20 + 12));
                    out_s(" r8.key="); out_hex(rd32(recs + 8*20 + 8)); out_s("\n");
                }
            }
        }

        /* 2. Full 38-guard + 598-site FX3_SITES audit */
        uint32_t g_fail = 0, s_old = 0, s_new = 0, s_for = 0;
        uint32_t rec_old = 0, rec_new = 0, pb_old = 0, pb_new = 0;
        uint8_t cur[64];
        for (uint32_t i = 0; i < FX3_GUARD_COUNT; i++) {
            const struct fx3_guard *g = &FX3_GUARDS[i];
            if (dom_read_ro(&c, g->dom, g->addr, cur, g->len) != 0 ||
                !mem_eq(cur, FX3_POOL + g->off, g->len)) {
                g_fail++;
                if (g_fail <= 5) {
                    out_s("  GUARD_FAIL idx="); out_dec((int64_t)i);
                    out_s(" dom="); out_dec(g->dom); out_s(" addr="); out_hex(g->addr); out_s("\n");
                }
            }
        }
        for (uint32_t i = 0; i < FX3_SITE_COUNT; i++) {
            const struct fx3_site *s = &FX3_SITES[i];
            if (dom_read_ro(&c, s->dom, s->addr, cur, s->len) != 0) { s_for++; continue; }
            if (mem_eq(cur, FX3_POOL + s->old_off, s->len)) {
                s_old++; if (s->grp == GRP_REC) rec_old++; else pb_old++;
            } else if (mem_eq(cur, FX3_POOL + s->new_off, s->len)) {
                s_new++; if (s->grp == GRP_REC) rec_new++; else pb_new++;
            } else {
                s_for++;
                if (s_for <= 8) {
                    out_s("  FX3_FOREIGN idx="); out_dec((int64_t)i); out_s(" dom="); out_dec(s->dom);
                    out_s(" addr="); out_hex(s->addr); out_s(" got="); out_hex_bytes(cur, s->len); out_s("\n");
                }
            }
        }
        out_s("FX3_AUDIT: guards_fail="); out_dec(g_fail);
        out_s(" old="); out_dec(s_old); out_s(" new="); out_dec(s_new); out_s(" foreign="); out_dec(s_for);
        out_s(" (REC old="); out_dec(rec_old); out_s("/new="); out_dec(rec_new);
        out_s(" PB old="); out_dec(pb_old); out_s("/new="); out_dec(pb_new); out_s(")\n");

        /* 3. Full 321-site N4224_SITES audit */
        uint32_t n_stk = 0, n_og = 0, n_4224 = 0, n_for = 0;
        for (uint32_t i = 0; i < N4224_SITE_COUNT; i++) {
            const struct n4224_site *s = &N4224_SITES[i];
            uint8_t dom = (s->dom == N4224_DOM_AVCAM) ? DOM_AVCAM : DOM_LIBMPR;
            if (dom_read_ro(&c, dom, s->addr, cur, s->len) != 0) { n_for++; continue; }
            if (mem_eq(cur, N4224_BLOB + s->new_off, s->len)) n_4224++;
            else if (mem_eq(cur, N4224_BLOB + s->og_off, s->len)) n_og++;
            else if (mem_eq(cur, N4224_BLOB + s->stk_off, s->len)) n_stk++;
            else {
                n_for++;
                if (n_for <= 8) {
                    out_s("  N4224_FOREIGN idx="); out_dec((int64_t)i); out_s(" dom="); out_dec(s->dom);
                    out_s(" addr="); out_hex(s->addr); out_s(" got="); out_hex_bytes(cur, s->len); out_s("\n");
                }
            }
        }
        out_s("N4224_AUDIT: stk="); out_dec(n_stk); out_s(" og2560="); out_dec(n_og);
        out_s(" 4224="); out_dec(n_4224); out_s(" foreign="); out_dec(n_for); out_s("\n");
    } else {
        out_s("!! audit skipped: missing dmm_map or mem fds\n");
    }

    if (c.dmm_map_base) munmap(c.dmm_map_base, c.dmm_map_len);
    if (c.fd_selfmem >= 0) close(c.fd_selfmem);
    if (c.fd_mem >= 0) close(c.fd_mem);
    if (c.fd_mem_sync >= 0) close(c.fd_mem_sync);
    if (c.dmm_id && c.dmm_free) c.dmm_free(c.dmm_id);

    out_s("OUTCOME: STATUS_CHECK_DONE\n");
    out_s("== done, bytes written before this line: "); out_dec((int64_t)g_tot); out_s("\n");
    close(g_fd);
    g_fd = -1;
}

__attribute__((constructor))
static void status_ctor(void) { run_status(); }
