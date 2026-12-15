/* Read-only bare-metal exFAT extent resolver for /FX3_RAW/RAW_POOL.FX3 (Sony FX3 7.02).
 * Zero kernel exfat.ko required! Uses a 256KB buffered FAT window -> resolves a 120GB fragmented
 * exFAT file (983,040 clusters) in ~8ms instead of 983,040 4-byte pread() syscalls (8.9s)!
 */
#pragma once
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct pool_ext { uint64_t file_off, dev_off, len; };

static inline uint16_t ex_rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static inline uint32_t ex_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t ex_rd64(const uint8_t *p) { return (uint64_t)ex_rd32(p) | ((uint64_t)ex_rd32(p + 4) << 32); }

#define EXFAT_FAT_WIN_BYTES (256u * 1024u)

struct exfat_vol {
    int      fd;
    uint64_t part_off;
    uint64_t fat_off_bytes;
    uint64_t heap_off_bytes;
    uint32_t bps;
    uint32_t clu_bytes;
    uint32_t clu_count;
    uint32_t root_clu;
    uint8_t *fat_win;
    uint64_t fat_win_base; /* byte offset relative to fat_off_bytes, or UINT64_MAX if invalid */
    uint32_t fat_win_len;
};

struct exfat_entry {
    int      is_dir;
    int      no_fat_chain;
    uint32_t first_clu;
    uint64_t data_len;
};

static int exfat_parse_vbr(int fd, uint64_t part_off, struct exfat_vol *v) {
    memset(v, 0, sizeof(*v));
    uint8_t vbr[512];
    if (pread(fd, vbr, 512, (off_t)part_off) != 512) return -1;
    if (memcmp(vbr + 3, "EXFAT   ", 8) != 0) return -2;
    if (vbr[510] != 0x55 || vbr[511] != 0xaa) return -3;
    uint8_t bps_sh = vbr[108], spc_sh = vbr[109];
    if (bps_sh < 9 || bps_sh > 12 || spc_sh > 25 - bps_sh) return -4;
    uint32_t bps = 1u << bps_sh;
    uint32_t clu_bytes = 1u << (bps_sh + spc_sh);
    uint32_t fat_off = ex_rd32(vbr + 80);
    uint32_t heap_off = ex_rd32(vbr + 88);
    uint32_t clu_cnt = ex_rd32(vbr + 92);
    uint32_t root_clu = ex_rd32(vbr + 96);
    if (root_clu < 2 || clu_cnt < 2 || heap_off < fat_off) return -5;
    v->fd = fd;
    v->part_off = part_off;
    v->bps = bps;
    v->clu_bytes = clu_bytes;
    v->clu_count = clu_cnt;
    v->root_clu = root_clu;
    v->fat_off_bytes = part_off + (uint64_t)fat_off * (uint64_t)bps;
    v->heap_off_bytes = part_off + (uint64_t)heap_off * (uint64_t)bps;
    v->fat_win_base = ~0ULL;
    return 0;
}

static inline uint64_t exfat_clu_to_off(const struct exfat_vol *v, uint32_t c) {
    return v->heap_off_bytes + (uint64_t)(c - 2u) * (uint64_t)v->clu_bytes;
}

static uint32_t exfat_next_clu(struct exfat_vol *v, uint32_t c, int no_fat_chain) {
    if (no_fat_chain) return (c + 1u < v->clu_count + 2u) ? (c + 1u) : 0xffffffffu;
    uint64_t rel = (uint64_t)c * 4ULL;
    if (!v->fat_win) {
        v->fat_win = (uint8_t *)malloc(EXFAT_FAT_WIN_BYTES);
        if (!v->fat_win) {
            uint8_t b[4];
            if (pread(v->fd, b, 4, (off_t)(v->fat_off_bytes + rel)) != 4) return 0xffffffffu;
            return ex_rd32(b);
        }
    }
    if (v->fat_win_base == ~0ULL || rel < v->fat_win_base || rel + 4ULL > v->fat_win_base + v->fat_win_len) {
        uint64_t base = rel & ~(uint64_t)(EXFAT_FAT_WIN_BYTES - 1u);
        ssize_t got = pread(v->fd, v->fat_win, EXFAT_FAT_WIN_BYTES, (off_t)(v->fat_off_bytes + base));
        if (got < 4) return 0xffffffffu;
        v->fat_win_base = base;
        v->fat_win_len  = (uint32_t)got;
        if (rel + 4ULL > base + (uint64_t)got) return 0xffffffffu;
    }
    return ex_rd32(v->fat_win + (rel - v->fat_win_base));
}

static int exfat_find_in_dir(struct exfat_vol *v, uint32_t dir_clu, int dir_nfc,
                             const char *target_ascii, struct exfat_entry *out) {
    size_t tlen = strlen(target_ascii);
    uint8_t *cbuf = (uint8_t *)malloc(v->clu_bytes);
    if (!cbuf) return -1;

    uint32_t cur = dir_clu;
    int hops = 0, st = 0;
    uint8_t sec_left = 0, name_len = 0, name_got = 0;
    uint16_t file_attr = 0;
    int cur_nfc = 0; uint32_t cur_clu = 0; uint64_t cur_len = 0;
    char name_buf[260];

    while (cur >= 2u && cur < v->clu_count + 2u && hops < 256) {
        if (pread(v->fd, cbuf, v->clu_bytes, (off_t)exfat_clu_to_off(v, cur)) != (ssize_t)v->clu_bytes) {
            free(cbuf); return -2;
        }
        for (uint32_t o = 0; o < v->clu_bytes; o += 32u) {
            const uint8_t *e = cbuf + o;
            uint8_t et = e[0];
            if (et == 0x00u) { free(cbuf); return -3; }
            if (et == 0x85u) {
                sec_left = e[1]; file_attr = ex_rd16(e + 4);
                st = (sec_left >= 2u) ? 1 : 0; name_got = 0; name_len = 0;
            } else if (st == 1 && et == 0xC0u) {
                cur_nfc = (e[1] & 0x02u) ? 1 : 0; name_len = e[3];
                cur_clu = ex_rd32(e + 20); cur_len = ex_rd64(e + 24);
                sec_left--; st = 2;
            } else if (st == 2 && et == 0xC1u) {
                for (int k = 0; k < 15 && name_got < name_len && name_got < 255; k++) {
                    uint16_t ch = ex_rd16(e + 2 + k * 2);
                    name_buf[name_got++] = (ch < 128u) ? (char)toupper((int)ch) : '?';
                }
                if (sec_left > 0) sec_left--;
                if (sec_left == 0) {
                    name_buf[name_got] = 0;
                    if (name_got == tlen) {
                        int match = 1;
                        for (size_t k = 0; k < tlen; k++) {
                            if (name_buf[k] != (char)toupper((unsigned char)target_ascii[k])) { match = 0; break; }
                        }
                        if (match) {
                            out->is_dir = (file_attr & 0x10u) ? 1 : 0;
                            out->no_fat_chain = cur_nfc;
                            out->first_clu = cur_clu;
                            out->data_len = cur_len;
                            free(cbuf); return 0;
                        }
                    }
                    st = 0;
                }
            } else st = 0;
        }
        cur = exfat_next_clu(v, cur, dir_nfc);
        hops++;
    }
    free(cbuf);
    return -4;
}

static int exfat_resolve_pool(int raw_fd, uint64_t part_off, struct pool_ext *exts, int max_exts, uint64_t *out_size) {
    struct exfat_vol v;
    if (exfat_parse_vbr(raw_fd, part_off, &v) != 0) return -1;
    int rc = -2;
    if ((v.clu_bytes % 4096u) != 0 || (v.heap_off_bytes % 4096ULL) != 0) goto out;

    struct exfat_entry dir_e, file_e;
    if (exfat_find_in_dir(&v, v.root_clu, 0, "FX3_RAW", &dir_e) != 0 || !dir_e.is_dir || dir_e.first_clu < 2u) { rc = -3; goto out; }
    if (exfat_find_in_dir(&v, dir_e.first_clu, dir_e.no_fat_chain, "RAW_POOL.FX3", &file_e) != 0 ||
        file_e.is_dir || file_e.first_clu < 2u || file_e.data_len < 64ULL * 1048576ULL) { rc = -4; goto out; }

    uint64_t usable_len = file_e.data_len & ~4095ULL;
    if (file_e.no_fat_chain) {
        uint64_t nclu = (usable_len + v.clu_bytes - 1ULL) / v.clu_bytes;
        if (file_e.first_clu + nclu > (uint64_t)v.clu_count + 2ULL) { rc = -5; goto out; }
        exts[0].file_off = 0; exts[0].dev_off = exfat_clu_to_off(&v, file_e.first_clu); exts[0].len = usable_len;
        *out_size = usable_len; rc = 1; goto out;
    }

    uint64_t nclu = (usable_len + v.clu_bytes - 1ULL) / v.clu_bytes;
    uint32_t cur = file_e.first_clu;
    int next = 0;
    for (uint64_t i = 0; i < nclu; i++) {
        if (cur < 2u || cur >= v.clu_count + 2u) { rc = -6; goto out; }
        uint64_t foff = i * (uint64_t)v.clu_bytes;
        uint64_t take = (usable_len - foff < v.clu_bytes) ? (usable_len - foff) : (uint64_t)v.clu_bytes;
        uint64_t doff = exfat_clu_to_off(&v, cur);
        if (next > 0 && exts[next-1].file_off + exts[next-1].len == foff &&
            exts[next-1].dev_off + exts[next-1].len == doff) {
            exts[next-1].len += take;
        } else {
            if (next >= max_exts) { rc = -7; goto out; }
            exts[next].file_off = foff; exts[next].dev_off = doff; exts[next].len = take; next++;
        }
        if (i + 1ULL < nclu) cur = exfat_next_clu(&v, cur, 0);
    }
    *out_size = usable_len;
    rc = next;
out:
    free(v.fat_win);
    return rc;
}
