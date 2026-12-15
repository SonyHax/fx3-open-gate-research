/* Read-only FAT32 + exFAT SD/CFexpress extractor & DOOM launcher for Sony ILME-FX3 (Ver. 7.02).
 *
 * Sony FX3 accesses SD/CFexpress cards via PrFILE2 directly on raw block devices (/dev/mmca,
 * /dev/mmcb, /dev/sxs_blk0, etc.) rather than mounting them in Linux VFS (and the FX3 kernel
 * has no exfat driver). This small standalone binary scans /dev/ block devices read-only,
 * parses MBR + FAT32 or exFAT root directories, copies DOOM_FX3 + DOOM1.WAD (or DOOM.WAD /
 * DOOM2.WAD) into pure-RAM /tmp_wbshd/, and execs DOOM directly — zero flash writes!
 *
 * Host test mode:
 *   ./fx3_sd_extract_host --image disk.img --out-dir /tmp/out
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
#include <dirent.h>
#include <sys/stat.h>

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int pread_full(int fd, void *buf, size_t n, uint64_t off) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, p + got, n - got, (off_t)(off + got));
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = write(fd, p + sent, n - sent);
        if (w <= 0) return -1;
        sent += (size_t)w;
    }
    return 0;
}

static int eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

typedef struct {
    int      found_bin;
    uint32_t bin_cluster;
    uint64_t bin_size;
    int      bin_contig;

    int      found_wad;
    char     wad_name[32];
    uint32_t wad_cluster;
    uint64_t wad_size;
    int      wad_contig;
} found_files_t;

static void record_match(found_files_t *ff, const char *name, uint32_t cluster, uint64_t size, int contig) {
    if (size < 1024 || size > 64ULL * 1024ULL * 1024ULL || cluster < 2) return;
    if (!ff->found_bin && eq_ci(name, "DOOM_FX3")) {
        ff->found_bin = 1;
        ff->bin_cluster = cluster;
        ff->bin_size = size;
        ff->bin_contig = contig;
    } else if (!ff->found_wad && (eq_ci(name, "DOOM1.WAD") || eq_ci(name, "DOOM.WAD") || eq_ci(name, "DOOM2.WAD"))) {
        ff->found_wad = 1;
        snprintf(ff->wad_name, sizeof(ff->wad_name), "%s", name);
        ff->wad_cluster = cluster;
        ff->wad_size = size;
        ff->wad_contig = contig;
    }
}

typedef struct {
    int      fd;
    uint64_t fat_off;
    int      is_exfat;
    uint64_t win_off;
    size_t   win_len;
    uint8_t  buf[65536];
} fat_cache_t;

static void fat_cache_init(fat_cache_t *fc, int fd, uint64_t fat_off, int is_exfat) {
    fc->fd = fd;
    fc->fat_off = fat_off;
    fc->is_exfat = is_exfat;
    fc->win_off = UINT64_MAX;
    fc->win_len = 0;
}

static uint32_t fat_cache_next(fat_cache_t *fc, uint32_t cluster) {
    uint64_t pos = fc->fat_off + (uint64_t)cluster * 4ULL;
    if (fc->win_off == UINT64_MAX || pos < fc->win_off || pos + 4ULL > fc->win_off + fc->win_len) {
        uint64_t aligned = pos & ~4095ULL;
        ssize_t r = pread(fc->fd, fc->buf, sizeof(fc->buf), (off_t)aligned);
        if (r < 4) return 0xFFFFFFFFu;
        fc->win_off = aligned;
        fc->win_len = (size_t)r;
        if (pos + 4ULL > fc->win_off + fc->win_len) return 0xFFFFFFFFu;
    }
    uint32_t v = rd32(fc->buf + (size_t)(pos - fc->win_off));
    return fc->is_exfat ? v : (v & 0x0FFFFFFFu);
}

static uint32_t read_fat_next(int fd, uint64_t fat_off, uint32_t cluster, int is_exfat) {
    uint8_t b[4];
    if (pread_full(fd, b, 4, fat_off + (uint64_t)cluster * 4ULL) != 0) return 0xFFFFFFFFu;
    uint32_t v = rd32(b);
    return is_exfat ? v : (v & 0x0FFFFFFFu);
}

static int extract_clusters(
    int src_fd, uint64_t fat_off, uint64_t heap_off, uint32_t cluster_size,
    uint32_t first_cluster, uint64_t file_size, int contig, int is_exfat,
    const char *dst_path, mode_t mode
) {
    int out = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (out < 0) return -1;

    /* Coalesce contiguous runs into up to 512 KB sequential reads + 64 KB FAT cache */
    size_t io_cap = 512u * 1024u;
    if (cluster_size > io_cap) io_cap = cluster_size;
    uint8_t *buf = (uint8_t *)malloc(io_cap);
    if (!buf) { close(out); unlink(dst_path); return -2; }

    fat_cache_t fc;
    fat_cache_init(&fc, src_fd, fat_off, is_exfat);

    uint64_t rem = file_size;
    uint32_t cl = first_cluster;
    uint32_t max_hops = (uint32_t)(file_size / cluster_size) + 4u;
    uint32_t end_mark = is_exfat ? 0xFFFFFFF8u : 0x0FFFFFF8u;
    uint32_t hops = 0;

    while (rem > 0 && hops < max_hops) {
        if (cl < 2u || cl >= end_mark) { free(buf); close(out); unlink(dst_path); return -3; }
        uint32_t run_start = cl;
        uint64_t run_bytes = (rem > cluster_size) ? cluster_size : rem;
        hops++;

        /* Extend contiguous run up to io_cap */
        uint32_t next_cl = 0;
        int have_next = 0;
        while (run_bytes < rem && run_bytes + cluster_size <= io_cap && hops < max_hops) {
            uint32_t nc = contig ? (cl + 1u) : fat_cache_next(&fc, cl);
            if (nc != cl + 1u) {
                next_cl = nc;
                have_next = 1;
                break;
            }
            cl = nc;
            uint64_t left = rem - run_bytes;
            run_bytes += (left > cluster_size) ? cluster_size : left;
            hops++;
        }

        uint64_t off = heap_off + (uint64_t)(run_start - 2u) * (uint64_t)cluster_size;
        if (pread_full(src_fd, buf, (size_t)run_bytes, off) != 0 || write_full(out, buf, (size_t)run_bytes) != 0) {
            free(buf); close(out); unlink(dst_path); return -4;
        }
        rem -= run_bytes;
        if (rem > 0) {
            cl = have_next ? next_cl : (contig ? (cl + 1u) : fat_cache_next(&fc, cl));
        }
    }

    free(buf);
    close(out);
    if (rem != 0) { unlink(dst_path); return -5; }
    chmod(dst_path, mode);
    return 0;
}

/* --------------------- exFAT root directory scanner --------------------- */
static int try_exfat(int fd, uint64_t part_off, const uint8_t vbr[512], const char *out_dir, char *out_wad, size_t wad_cap) {
    if (memcmp(vbr + 3, "EXFAT   ", 8) != 0) return -1;
    uint32_t bps_shift = vbr[108];
    uint32_t spc_shift = vbr[109];
    if (bps_shift < 9 || bps_shift > 12 || spc_shift > 25 || bps_shift + spc_shift > 25) return -2;
    uint32_t bps = 1u << bps_shift;
    uint32_t cluster_size = 1u << (bps_shift + spc_shift);
    uint64_t fat_off  = part_off + (uint64_t)rd32(vbr + 80) * bps;
    uint64_t heap_off = part_off + (uint64_t)rd32(vbr + 88) * bps;
    uint32_t root_cl  = rd32(vbr + 96);
    if (root_cl < 2u || cluster_size < 512u || cluster_size > 32u * 1024u * 1024u) return -3;

    uint8_t *cbuf = (uint8_t *)malloc(cluster_size);
    if (!cbuf) return -4;

    found_files_t ff;
    memset(&ff, 0, sizeof(ff));

    int state = 0; /* 0=idle, 1=expect 0xC0, 2=collect 0xC1 */
    int sec_rem = 0;
    int is_dir = 0;
    int cur_contig = 0;
    uint32_t cur_cl = 0;
    uint64_t cur_sz = 0;
    int name_want = 0, name_pos = 0;
    char name_buf[260];

    uint32_t cl = root_cl;
    for (int hop = 0; hop < 64 && cl >= 2u && cl < 0xFFFFFFF8u; hop++) {
        uint64_t coff = heap_off + (uint64_t)(cl - 2u) * cluster_size;
        if (pread_full(fd, cbuf, cluster_size, coff) != 0) break;
        int hit_end = 0;
        for (uint32_t off = 0; off + 32u <= cluster_size; off += 32u) {
            const uint8_t *e = cbuf + off;
            uint8_t etype = e[0];
            if (etype == 0x00u) { hit_end = 1; break; }
            if (etype == 0x85u) {
                sec_rem = e[1];
                is_dir = (rd16(e + 4) & 0x10u) ? 1 : 0;
                state = (sec_rem >= 2 && !is_dir) ? 1 : 0;
                name_pos = 0;
                name_buf[0] = '\0';
            } else if (state == 1 && etype == 0xC0u) {
                cur_contig = (e[1] & 0x02u) ? 1 : 0;
                name_want = e[3];
                cur_cl = rd32(e + 20);
                cur_sz = rd64(e + 24);
                sec_rem--;
                state = 2;
            } else if (state == 2 && etype == 0xC1u) {
                for (int k = 0; k < 15 && name_pos < name_want && name_pos < 255; k++) {
                    uint16_t ch = rd16(e + 2 + k * 2);
                    name_buf[name_pos++] = (ch < 128u) ? (char)ch : '_';
                }
                name_buf[name_pos] = '\0';
                sec_rem--;
                if (sec_rem <= 0 || name_pos >= name_want) {
                    record_match(&ff, name_buf, cur_cl, cur_sz, cur_contig);
                    state = 0;
                }
            } else {
                state = 0;
            }
        }
        if (hit_end || (ff.found_bin && ff.found_wad)) break;
        cl = read_fat_next(fd, fat_off, cl, 1);
    }
    free(cbuf);

    if (!ff.found_bin || !ff.found_wad) return 1;

    char bin_dst[256];
    snprintf(bin_dst, sizeof(bin_dst), "%s/doom_fx3", out_dir);
    snprintf(out_wad, wad_cap, "%s/%s", out_dir, ff.wad_name);
    fprintf(stderr, "[sd_extract] exFAT match! DOOM_FX3=%llu B (cl=%u contig=%d), %s=%llu B (cl=%u contig=%d)\n",
            (unsigned long long)ff.bin_size, ff.bin_cluster, ff.bin_contig,
            ff.wad_name, (unsigned long long)ff.wad_size, ff.wad_cluster, ff.wad_contig);

    if (extract_clusters(fd, fat_off, heap_off, cluster_size, ff.bin_cluster, ff.bin_size, ff.bin_contig, 1, bin_dst, 0755) != 0)
        return -10;
    if (extract_clusters(fd, fat_off, heap_off, cluster_size, ff.wad_cluster, ff.wad_size, ff.wad_contig, 1, out_wad, 0644) != 0)
        return -11;
    return 0;
}

/* --------------------- FAT32 root directory scanner --------------------- */
static void decode_83(const uint8_t *e, char out[16]) {
    int p = 0;
    for (int i = 0; i < 8 && e[i] != ' '; i++) out[p++] = (char)e[i];
    if (e[8] != ' ') {
        out[p++] = '.';
        for (int i = 8; i < 11 && e[i] != ' '; i++) out[p++] = (char)e[i];
    }
    out[p] = '\0';
}

static int try_fat32(int fd, uint64_t part_off, const uint8_t vbr[512], const char *out_dir, char *out_wad, size_t wad_cap) {
    uint32_t bps = rd16(vbr + 11);
    uint32_t spc = vbr[13];
    uint32_t rsv = rd16(vbr + 14);
    uint32_t nfats = vbr[16];
    uint32_t root_ents = rd16(vbr + 17);
    uint32_t fat_sz32 = rd32(vbr + 36);
    uint32_t root_cl  = rd32(vbr + 44);
    if (bps != 512u && bps != 1024u && bps != 2048u && bps != 4096u) return -1;
    if (spc == 0u || (spc & (spc - 1u)) != 0u || nfats == 0u || nfats > 2u) return -1;
    if (root_ents != 0u || fat_sz32 == 0u || root_cl < 2u) return -1;
    if (memcmp(vbr + 82, "FAT32", 5) != 0) return -1;

    uint32_t cluster_size = bps * spc;
    uint64_t fat_off  = part_off + (uint64_t)rsv * bps;
    uint64_t heap_off = part_off + (uint64_t)(rsv + nfats * fat_sz32) * bps;

    uint8_t *cbuf = (uint8_t *)malloc(cluster_size);
    if (!cbuf) return -2;

    found_files_t ff;
    memset(&ff, 0, sizeof(ff));

    char lfn[260];
    int has_lfn = 0;
    memset(lfn, 0, sizeof(lfn));

    uint32_t cl = root_cl;
    for (int hop = 0; hop < 64 && cl >= 2u && cl < 0x0FFFFFF8u; hop++) {
        uint64_t coff = heap_off + (uint64_t)(cl - 2u) * cluster_size;
        if (pread_full(fd, cbuf, cluster_size, coff) != 0) break;
        int hit_end = 0;
        for (uint32_t off = 0; off + 32u <= cluster_size; off += 32u) {
            const uint8_t *e = cbuf + off;
            if (e[0] == 0x00u) { hit_end = 1; break; }
            if (e[0] == 0xE5u) { has_lfn = 0; continue; }
            uint8_t attr = e[11];
            if (attr == 0x0Fu) {
                int seq = e[0] & 0x1Fu;
                if (seq >= 1 && seq <= 20) {
                    if (e[0] & 0x40u) { memset(lfn, 0, sizeof(lfn)); has_lfn = 1; }
                    int base = (seq - 1) * 13;
                    static const int pos[13] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
                    for (int k = 0; k < 13 && base + k < 255; k++) {
                        uint16_t ch = rd16(e + pos[k]);
                        if (ch == 0x0000u || ch == 0xFFFFu) break;
                        lfn[base + k] = (ch < 128u) ? (char)ch : '_';
                    }
                }
                continue;
            }
            if ((attr & 0x18u) == 0u) { /* regular file (not volume label or subdir) */
                uint32_t fcl = ((uint32_t)rd16(e + 20) << 16) | (uint32_t)rd16(e + 26);
                uint32_t fsz = rd32(e + 28);
                char s83[16];
                decode_83(e, s83);
                record_match(&ff, s83, fcl, fsz, 0);
                if (has_lfn && lfn[0]) record_match(&ff, lfn, fcl, fsz, 0);
            }
            has_lfn = 0;
        }
        if (hit_end || (ff.found_bin && ff.found_wad)) break;
        cl = read_fat_next(fd, fat_off, cl, 0);
    }
    free(cbuf);

    if (!ff.found_bin || !ff.found_wad) return 1;

    char bin_dst[256];
    snprintf(bin_dst, sizeof(bin_dst), "%s/doom_fx3", out_dir);
    snprintf(out_wad, wad_cap, "%s/%s", out_dir, ff.wad_name);
    fprintf(stderr, "[sd_extract] FAT32 match! DOOM_FX3=%llu B (cl=%u), %s=%llu B (cl=%u)\n",
            (unsigned long long)ff.bin_size, ff.bin_cluster,
            ff.wad_name, (unsigned long long)ff.wad_size, ff.wad_cluster);

    if (extract_clusters(fd, fat_off, heap_off, cluster_size, ff.bin_cluster, ff.bin_size, 0, 0, bin_dst, 0755) != 0)
        return -10;
    if (extract_clusters(fd, fat_off, heap_off, cluster_size, ff.wad_cluster, ff.wad_size, 0, 0, out_wad, 0644) != 0)
        return -11;
    return 0;
}

static int scan_block_device(const char *dev_path, const char *out_dir, char *out_wad, size_t wad_cap) {
    int fd = open(dev_path, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t sec0[512];
    if (pread_full(fd, sec0, 512, 0) != 0) { close(fd); return -2; }

    /* 1. Try raw volume at offset 0 (superfloppy or partition node like /dev/mmcaa) */
    if (try_exfat(fd, 0, sec0, out_dir, out_wad, wad_cap) == 0) { close(fd); return 0; }
    if (try_fat32(fd, 0, sec0, out_dir, out_wad, wad_cap) == 0) { close(fd); return 0; }

    /* 2. Try MBR (or GPT protective MBR 0xEE) partition entries */
    if (sec0[510] == 0x55u && sec0[511] == 0xAAu) {
        int is_gpt = 0;
        for (int p = 0; p < 4; p++) {
            const uint8_t *pe = sec0 + 446 + p * 16;
            uint8_t ptype = pe[4];
            uint32_t lba = rd32(pe + 8);
            if (ptype == 0xEEu) { is_gpt = 1; continue; }
            if (ptype == 0u || lba == 0u) continue;
            uint64_t poff = (uint64_t)lba * 512ULL;
            uint8_t vbr[512];
            if (pread_full(fd, vbr, 512, poff) != 0) continue;
            if (try_exfat(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) { close(fd); return 0; }
            if (try_fat32(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) { close(fd); return 0; }
        }
        if (is_gpt) {
            uint8_t hdr[512];
            if (pread_full(fd, hdr, 512, 512) == 0 && memcmp(hdr, "EFI PART", 8) == 0) {
                uint64_t part_lba = rd64(hdr + 72);
                uint32_t num_parts = rd32(hdr + 80);
                uint32_t ent_sz = rd32(hdr + 84);
                if (num_parts > 16u) num_parts = 16u;
                if (ent_sz >= 128u && ent_sz <= 512u) {
                    uint8_t ent[512];
                    for (uint32_t i = 0; i < num_parts; i++) {
                        if (pread_full(fd, ent, ent_sz, part_lba * 512ULL + (uint64_t)i * ent_sz) != 0) break;
                        uint64_t flba = rd64(ent + 32);
                        if (flba == 0ULL) continue;
                        uint64_t poff = flba * 512ULL;
                        uint8_t vbr[512];
                        if (pread_full(fd, vbr, 512, poff) != 0) continue;
                        if (try_exfat(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) { close(fd); return 0; }
                        if (try_fat32(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) { close(fd); return 0; }
                    }
                }
            }
        }
    }

    close(fd);
    return 1;
}

static int scan_all_fx3_devs(const char *out_dir, char *out_wad, size_t wad_cap, int log_devs) {
    /* Priority list of known Sony FX3 SD / CFexpress block devices */
    static const char *const priority[] = {
        "/dev/mmca", "/dev/mmcaa", "/dev/mmcb", "/dev/mmcba",
        "/dev/mmcc", "/dev/mmcd", "/dev/sxs_blk0", "/dev/sxs_blk1",
        "/dev/mmcblk0", "/dev/mmcblk0p1", "/dev/mmcblk1", "/dev/mmcblk1p1",
    };
    for (size_t i = 0; i < sizeof(priority) / sizeof(priority[0]); i++) {
        if (access(priority[i], R_OK) == 0) {
            if (log_devs) fprintf(stderr, "[sd_extract] probing %s\n", priority[i]);
            if (scan_block_device(priority[i], out_dir, out_wad, wad_cap) == 0) return 0;
        }
    }
    /* Dynamic /dev scan for any other mmc* / sxs* / sd* / ms* block node */
    DIR *d = opendir("/dev");
    if (!d) return 1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *n = de->d_name;
        if (strncmp(n, "mmc", 3) != 0 && strncmp(n, "sxs", 3) != 0 &&
            strncmp(n, "sd", 2) != 0 && strncmp(n, "ms", 2) != 0) continue;
        char path[128];
        snprintf(path, sizeof(path), "/dev/%s", n);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISBLK(st.st_mode)) continue;
        if (log_devs) fprintf(stderr, "[sd_extract] dyn-probing %s\n", path);
        if (scan_block_device(path, out_dir, out_wad, wad_cap) == 0) {
            closedir(d);
            return 0;
        }
    }
    closedir(d);
    return 1;
}

/* Wait until Sony's im.elf leaves USB Mass Storage mode (sysmode changes from initial USB value)
 * so DOOM launches right on the Title Screen AFTER USB unplug & live-view InfraInput init! */
#define FX3_APPFW_SYSMODE_OFF 0x08226d90ULL

/* Read live InfraInput key state from im.elf sub#9 (used to wait for user's MENU or PLAY tap
 * after USB unplug so Sony itself tears down the hardware live-view Shutter/ISO/XAVC overlay!) */
#define FX3_LIBOBJ_INFRA_PTR_OFF 0x002cde48ULL
#define FX3_KC_MENU              0x000001abu
#define FX3_KC_PLAY              0x000001f7u

static int find_im_maps(int *out_pid, uint64_t *out_appfw, uint64_t *out_libobj) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    int im_pid = -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        int pid = atoi(de->d_name);
        if (pid <= 1) continue;
        char p[64], cmd[256];
        snprintf(p, sizeof(p), "/proc/%d/cmdline", pid);
        int fd = open(p, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, cmd, sizeof(cmd) - 1);
        close(fd);
        if (n > 0) {
            cmd[n] = '\0';
            if (strstr(cmd, "im.elf")) { im_pid = pid; break; }
        }
    }
    closedir(d);
    if (im_pid < 0) return -2;

    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/maps", im_pid);
    FILE *fp = fopen(mp, "r");
    if (!fp) return -3;
    uint64_t appfw = 0, libobj = 0;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        unsigned long long s = 0;
        if (sscanf(line, "%llx-", &s) != 1) continue;
        if (!appfw  && strstr(line, "appFw.so"))  appfw  = (uint64_t)s;
        if (!libobj && strstr(line, "libObj.so")) libobj = (uint64_t)s;
        if (appfw && libobj) break;
    }
    fclose(fp);
    if (!appfw || !libobj) return -4;
    *out_pid = im_pid;
    *out_appfw = appfw;
    *out_libobj = libobj;
    return 0;
}

static int read_fx3_sysmode(uint32_t *out_mode) {
    int im_pid = -1;
    uint64_t appfw = 0, libobj = 0;
    if (find_im_maps(&im_pid, &appfw, &libobj) != 0) return -1;
    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/mem", im_pid);
    int mfd = open(mp, O_RDONLY);
    if (mfd < 0) return -5;
    uint32_t v = 0;
    ssize_t r = pread(mfd, &v, 4, (off_t)(appfw + FX3_APPFW_SYSMODE_OFF));
    close(mfd);
    if (r != 4) return -6;
    *out_mode = v;
    return 0;
}

/* Wait for user to tap MENU (works from Playback, Photo, or Movie mode!) so DOOM NEVER launches
 * mid-USB-disconnect/DMM-reallocation AND Sony's Menu screen hides all live-view overlays! */
static int wait_for_menu_tap(int max_sec) {
    int im_pid = -1;
    uint64_t appfw = 0, libobj = 0;
    if (find_im_maps(&im_pid, &appfw, &libobj) != 0) return -1;
    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/mem", im_pid);
    int mfd = open(mp, O_RDONLY);
    if (mfd < 0) return -2;

    uint64_t infra = 0, node = 0;
    if (pread(mfd, &infra, 8, (off_t)(libobj + FX3_LIBOBJ_INFRA_PTR_OFF)) != 8 || infra < 0x10000ULL ||
        pread(mfd, &node, 8, (off_t)(infra + 0xf0ULL)) != 8) {
        close(mfd); return -3;
    }

    uint64_t menu_addr = 0;
    for (int hop = 0; hop < 64 && node >= 0x10000ULL; hop++) {
        uint64_t next = 0, arr = 0;
        uint32_t cnt = 0;
        if (pread(mfd, &next, 8, (off_t)(node + 0x00ULL)) != 8) break;
        if (pread(mfd, &cnt,  4, (off_t)(node + 0x40ULL)) != 4) break;
        if (pread(mfd, &arr,  8, (off_t)(node + 0x48ULL)) != 8) break;
        if (cnt >= 100 && cnt <= 4096 && arr >= 0x10000ULL) {
            uint8_t chunk[32 * 0x50];
            uint32_t i = 0;
            while (i < cnt) {
                uint32_t take = cnt - i;
                if (take > 32) take = 32;
                if (pread(mfd, chunk, take * 0x50u, (off_t)(arr + (uint64_t)i * 0x50ULL)) != (ssize_t)(take * 0x50u)) break;
                for (uint32_t j = 0; j < take; j++) {
                    uint32_t kc = rd32(chunk + j * 0x50u + 0x04u);
                    if (kc == FX3_KC_MENU) {
                        menu_addr = arr + (uint64_t)(i + j) * 0x50ULL + 0x14ULL;
                        break;
                    }
                }
                if (menu_addr) break;
                i += take;
            }
            if (menu_addr) break;
        }
        node = next;
    }

    if (!menu_addr) { close(mfd); return -4; }

    fprintf(stderr, "[sd_extract] Armed! Waiting up to %ds for user to unplug USB & tap MENU...\n", max_sec);
    fflush(stderr);
    for (int t = 0; t < max_sec * 20; t++) {
        uint32_t vm = 0;
        if (pread(mfd, &vm, 4, (off_t)menu_addr) == 4 && (vm == 1u || vm == 2u)) {
            fprintf(stderr, "[sd_extract] MENU tapped! Letting Sony finish opening Menu (1.5s)...\n");
            fflush(stderr);
            for (int r = 0; r < 40; r++) {
                if (pread(mfd, &vm, 4, (off_t)menu_addr) == 4 && vm == 0u) break;
                usleep(50000u);
            }
            close(mfd);
            usleep(1500000u);
            return 0;
        }
        usleep(50000u);
    }
    close(mfd);
    return 1; /* timed out safely without ever launching mid-transition */
}

int main(int argc, char **argv) {
    const char *image = NULL;
    const char *out_dir = "/tmp_wbshd";
    int wait_sec = 90;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--image") == 0 && i + 1 < argc) image = argv[++i];
        else if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) out_dir = argv[++i];
        else if (strcmp(argv[i], "--wait") == 0 && i + 1 < argc) wait_sec = atoi(argv[++i]);
    }

    char wad_dst[256] = {0};
    if (image) {
        int rc = scan_block_device(image, out_dir, wad_dst, sizeof(wad_dst));
        fprintf(stderr, "[sd_extract] image=%s rc=%d wad=%s\n", image, rc, wad_dst);
        return (rc == 0) ? 0 : 1;
    }

    fprintf(stderr, "[sd_extract] started (wait=%ds, out=%s)\n", wait_sec, out_dir);
    sleep(2); /* let USB service mode finish cleanly */

    for (int s = 0; s < wait_sec; s++) {
        if (scan_all_fx3_devs(out_dir, wad_dst, sizeof(wad_dst), (s == 0 || s == 5)) == 0) {
            char bin_dst[256];
            snprintf(bin_dst, sizeof(bin_dst), "%s/doom_fx3", out_dir);
            fprintf(stderr, "[sd_extract] Extracted OK! Waiting for user to unplug USB & tap MENU...\n");
            fflush(stderr);
            sleep(2); /* guard against stale key state during USB exit */
            (void)read_fx3_sysmode;
            if (wait_for_menu_tap(90) != 0) {
                fprintf(stderr, "[sd_extract] No MENU tap within 90s — exiting safely without launching.\n");
                return 0;
            }

            fprintf(stderr, "[sd_extract] Launching %s -iwad %s\n", bin_dst, wad_dst);
            fflush(stderr);
            execl(bin_dst, "doom_fx3", "-iwad", wad_dst, (char *)NULL);
            fprintf(stderr, "[sd_extract] execl(%s) failed errno=%d\n", bin_dst, errno);
            return 2;
        }
        sleep(1);
    }

    fprintf(stderr, "[sd_extract] timed out after %ds waiting for DOOM_FX3 + DOOM1.WAD on SD/CFexpress\n", wait_sec);
    return 3;
}
