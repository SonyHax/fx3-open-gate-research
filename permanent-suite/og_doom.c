/* Permanent, zero-flash SD/CFexpress DOOM launcher for Sony ILME-FX3 (Ver. 7.02).
 *
 * Reads DOOM_FX3 + DOOM1.WAD (or DOOM.WAD / DOOM2.WAD) directly from raw /dev/mmc* or
 * /dev/sxs* (FAT32 or exFAT, raw/MBR/GPT) into pure-RAM /tmp_wbshd/, then execs DOOM
 * synchronously on the FX3 flip-out LCD with audio & controls. Zero flash writes.
 */
#define _GNU_SOURCE
#include "og_doom.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static uint16_t dm_rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t dm_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t dm_rd64(const uint8_t *p) {
    return (uint64_t)dm_rd32(p) | ((uint64_t)dm_rd32(p + 4) << 32);
}

static int dm_pread_all(int fd, void *buf, size_t n, uint64_t off) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, p + got, n - got, (off_t)(off + got));
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static int dm_write_all(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = write(fd, p + sent, n - sent);
        if (w <= 0) return -1;
        sent += (size_t)w;
    }
    return 0;
}

static int dm_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

typedef struct {
    int      has_bin, bin_contig;
    uint32_t bin_cl;
    uint64_t bin_sz;
    int      has_wad, wad_contig;
    char     wad_name[32];
    uint32_t wad_cl;
    uint64_t wad_sz;
} dm_found_t;

static void dm_record(dm_found_t *ff, const char *name, uint32_t cl, uint64_t sz, int contig) {
    if (sz < 1024ULL || sz > 64ULL * 1024ULL * 1024ULL || cl < 2u) return;
    if (!ff->has_bin && dm_eq_ci(name, "DOOM_FX3")) {
        ff->has_bin = 1; ff->bin_cl = cl; ff->bin_sz = sz; ff->bin_contig = contig;
    } else if (!ff->has_wad && (dm_eq_ci(name, "DOOM1.WAD") || dm_eq_ci(name, "DOOM.WAD") || dm_eq_ci(name, "DOOM2.WAD"))) {
        ff->has_wad = 1; ff->wad_cl = cl; ff->wad_sz = sz; ff->wad_contig = contig;
        snprintf(ff->wad_name, sizeof(ff->wad_name), "%s", name);
    }
}

typedef struct {
    int      fd, is_exfat;
    uint64_t fat_off, win_off;
    size_t   win_len;
    uint8_t  buf[65536];
} dm_fat_t;

static uint32_t dm_fat_next(dm_fat_t *fc, uint32_t cl) {
    uint64_t pos = fc->fat_off + (uint64_t)cl * 4ULL;
    if (fc->win_off == UINT64_MAX || pos < fc->win_off || pos + 4ULL > fc->win_off + fc->win_len) {
        uint64_t al = pos & ~4095ULL;
        ssize_t r = pread(fc->fd, fc->buf, sizeof(fc->buf), (off_t)al);
        if (r < 4) return 0xFFFFFFFFu;
        fc->win_off = al; fc->win_len = (size_t)r;
        if (pos + 4ULL > fc->win_off + fc->win_len) return 0xFFFFFFFFu;
    }
    uint32_t v = dm_rd32(fc->buf + (size_t)(pos - fc->win_off));
    return fc->is_exfat ? v : (v & 0x0FFFFFFFu);
}

static int dm_extract_file(
    int fd, uint64_t fat_off, uint64_t heap_off, uint32_t cl_sz,
    uint32_t first_cl, uint64_t fsz, int contig, int is_exfat,
    const char *dst, mode_t mode
) {
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (out < 0) return -1;
    size_t io_cap = (cl_sz > 512u * 1024u) ? cl_sz : (512u * 1024u);
    uint8_t *buf = (uint8_t *)malloc(io_cap);
    if (!buf) { close(out); unlink(dst); return -2; }

    dm_fat_t *fc = (dm_fat_t *)malloc(sizeof(dm_fat_t));
    if (!fc) { free(buf); close(out); unlink(dst); return -2; }
    fc->fd = fd; fc->fat_off = fat_off; fc->is_exfat = is_exfat;
    fc->win_off = UINT64_MAX; fc->win_len = 0;

    uint64_t rem = fsz;
    uint32_t cl = first_cl, hops = 0;
    uint32_t max_hops = (uint32_t)(fsz / cl_sz) + 4u;
    uint32_t end_mark = is_exfat ? 0xFFFFFFF8u : 0x0FFFFFF8u;

    while (rem > 0 && hops < max_hops) {
        if (cl < 2u || cl >= end_mark) { rem = 1; break; }
        uint32_t run_cl = cl;
        uint64_t run_b  = (rem > cl_sz) ? cl_sz : rem;
        hops++;
        uint32_t nxt = 0; int have_nxt = 0;
        while (run_b < rem && run_b + cl_sz <= io_cap && hops < max_hops) {
            uint32_t nc = contig ? (cl + 1u) : dm_fat_next(fc, cl);
            if (nc != cl + 1u) { nxt = nc; have_nxt = 1; break; }
            cl = nc;
            uint64_t left = rem - run_b;
            run_b += (left > cl_sz) ? cl_sz : left;
            hops++;
        }
        uint64_t off = heap_off + (uint64_t)(run_cl - 2u) * cl_sz;
        if (dm_pread_all(fd, buf, (size_t)run_b, off) != 0 || dm_write_all(out, buf, (size_t)run_b) != 0) {
            rem = 1; break;
        }
        rem -= run_b;
        if (rem > 0) cl = have_nxt ? nxt : (contig ? (cl + 1u) : dm_fat_next(fc, cl));
    }

    free(fc); free(buf); close(out);
    if (rem != 0) { unlink(dst); return -3; }
    chmod(dst, mode);
    return 0;
}

static int dm_finish_extract(
    int fd, uint64_t fat_off, uint64_t heap_off, uint32_t cl_sz, int is_exfat,
    const dm_found_t *ff, const char *out_dir, char *out_wad, size_t wad_cap
) {
    char bin_dst[256];
    snprintf(bin_dst, sizeof(bin_dst), "%s/doom_fx3", out_dir);
    snprintf(out_wad, wad_cap, "%s/%s", out_dir, ff->wad_name);
    if (dm_extract_file(fd, fat_off, heap_off, cl_sz, ff->bin_cl, ff->bin_sz, ff->bin_contig, is_exfat, bin_dst, 0755) != 0)
        return -10;
    if (dm_extract_file(fd, fat_off, heap_off, cl_sz, ff->wad_cl, ff->wad_sz, ff->wad_contig, is_exfat, out_wad, 0644) != 0)
        return -11;
    return 0;
}

static int dm_try_exfat(int fd, uint64_t poff, const uint8_t vbr[512], const char *out_dir, char *out_wad, size_t wad_cap) {
    if (memcmp(vbr + 3, "EXFAT   ", 8) != 0) return -1;
    uint32_t bs = vbr[108], ss = vbr[109];
    if (bs < 9u || bs > 12u || ss > 25u || bs + ss > 25u) return -2;
    uint32_t bps = 1u << bs, cl_sz = 1u << (bs + ss);
    uint64_t fat_off  = poff + (uint64_t)dm_rd32(vbr + 80) * bps;
    uint64_t heap_off = poff + (uint64_t)dm_rd32(vbr + 88) * bps;
    uint32_t cl = dm_rd32(vbr + 96);
    if (cl < 2u || cl_sz < 512u || cl_sz > 32u * 1024u * 1024u) return -3;

    uint8_t *cbuf = (uint8_t *)malloc(cl_sz);
    if (!cbuf) return -4;
    dm_found_t ff; memset(&ff, 0, sizeof(ff));
    int st = 0, srem = 0, contig = 0, nwant = 0, npos = 0;
    uint32_t ccl = 0; uint64_t csz = 0;
    char nbuf[260];

    for (int hop = 0; hop < 64 && cl >= 2u && cl < 0xFFFFFFF8u; hop++) {
        if (dm_pread_all(fd, cbuf, cl_sz, heap_off + (uint64_t)(cl - 2u) * cl_sz) != 0) break;
        int end = 0;
        for (uint32_t off = 0; off + 32u <= cl_sz; off += 32u) {
            const uint8_t *e = cbuf + off;
            uint8_t tp = e[0];
            if (tp == 0x00u) { end = 1; break; }
            if (tp == 0x85u) {
                srem = e[1];
                st = (srem >= 2 && !(dm_rd16(e + 4) & 0x10u)) ? 1 : 0;
                npos = 0; nbuf[0] = '\0';
            } else if (st == 1 && tp == 0xC0u) {
                contig = (e[1] & 0x02u) ? 1 : 0;
                nwant = e[3]; ccl = dm_rd32(e + 20); csz = dm_rd64(e + 24);
                srem--; st = 2;
            } else if (st == 2 && tp == 0xC1u) {
                for (int k = 0; k < 15 && npos < nwant && npos < 255; k++) {
                    uint16_t ch = dm_rd16(e + 2 + k * 2);
                    nbuf[npos++] = (ch < 128u) ? (char)ch : '_';
                }
                nbuf[npos] = '\0';
                if (--srem <= 0 || npos >= nwant) { dm_record(&ff, nbuf, ccl, csz, contig); st = 0; }
            } else {
                st = 0;
            }
        }
        if (end || (ff.has_bin && ff.has_wad)) break;
        uint8_t fb[4];
        if (dm_pread_all(fd, fb, 4, fat_off + (uint64_t)cl * 4ULL) != 0) break;
        cl = dm_rd32(fb);
    }
    free(cbuf);
    if (!ff.has_bin || !ff.has_wad) return 1;
    return dm_finish_extract(fd, fat_off, heap_off, cl_sz, 1, &ff, out_dir, out_wad, wad_cap);
}

static int dm_try_fat32(int fd, uint64_t poff, const uint8_t vbr[512], const char *out_dir, char *out_wad, size_t wad_cap) {
    uint32_t bps = dm_rd16(vbr + 11), spc = vbr[13], rsv = dm_rd16(vbr + 14), nfats = vbr[16];
    uint32_t fatsz = dm_rd32(vbr + 36), cl = dm_rd32(vbr + 44);
    if ((bps != 512u && bps != 1024u && bps != 2048u && bps != 4096u) ||
        spc == 0u || (spc & (spc - 1u)) != 0u || nfats == 0u || nfats > 2u ||
        dm_rd16(vbr + 17) != 0u || fatsz == 0u || cl < 2u || memcmp(vbr + 82, "FAT32", 5) != 0) return -1;

    uint32_t cl_sz = bps * spc;
    uint64_t fat_off  = poff + (uint64_t)rsv * bps;
    uint64_t heap_off = poff + (uint64_t)(rsv + nfats * fatsz) * bps;
    uint8_t *cbuf = (uint8_t *)malloc(cl_sz);
    if (!cbuf) return -2;

    dm_found_t ff; memset(&ff, 0, sizeof(ff));
    char lfn[260]; int has_lfn = 0;
    memset(lfn, 0, sizeof(lfn));

    for (int hop = 0; hop < 64 && cl >= 2u && cl < 0x0FFFFFF8u; hop++) {
        if (dm_pread_all(fd, cbuf, cl_sz, heap_off + (uint64_t)(cl - 2u) * cl_sz) != 0) break;
        int end = 0;
        for (uint32_t off = 0; off + 32u <= cl_sz; off += 32u) {
            const uint8_t *e = cbuf + off;
            if (e[0] == 0x00u) { end = 1; break; }
            if (e[0] == 0xE5u) { has_lfn = 0; continue; }
            if (e[11] == 0x0Fu) {
                int seq = e[0] & 0x1Fu;
                if (seq >= 1 && seq <= 20) {
                    if (e[0] & 0x40u) { memset(lfn, 0, sizeof(lfn)); has_lfn = 1; }
                    static const uint8_t lpos[13] = {1,3,5,7,9,14,16,18,20,22,24,28,30};
                    int base = (seq - 1) * 13;
                    for (int k = 0; k < 13 && base + k < 255; k++) {
                        uint16_t ch = dm_rd16(e + lpos[k]);
                        if (ch == 0u || ch == 0xFFFFu) break;
                        lfn[base + k] = (ch < 128u) ? (char)ch : '_';
                    }
                }
                continue;
            }
            if ((e[11] & 0x18u) == 0u) {
                uint32_t fcl = ((uint32_t)dm_rd16(e + 20) << 16) | dm_rd16(e + 26);
                uint32_t fsz = dm_rd32(e + 28);
                char s83[16]; int p = 0;
                for (int i = 0; i < 8 && e[i] != ' '; i++) s83[p++] = (char)e[i];
                if (e[8] != ' ') {
                    s83[p++] = '.';
                    for (int i = 8; i < 11 && e[i] != ' '; i++) s83[p++] = (char)e[i];
                }
                s83[p] = '\0';
                dm_record(&ff, s83, fcl, fsz, 0);
                if (has_lfn && lfn[0]) dm_record(&ff, lfn, fcl, fsz, 0);
            }
            has_lfn = 0;
        }
        if (end || (ff.has_bin && ff.has_wad)) break;
        uint8_t fb[4];
        if (dm_pread_all(fd, fb, 4, fat_off + (uint64_t)cl * 4ULL) != 0) break;
        cl = dm_rd32(fb) & 0x0FFFFFFFu;
    }
    free(cbuf);
    if (!ff.has_bin || !ff.has_wad) return 1;
    return dm_finish_extract(fd, fat_off, heap_off, cl_sz, 0, &ff, out_dir, out_wad, wad_cap);
}

static int dm_try_vol(int fd, uint64_t poff, const uint8_t vbr[512], const char *out_dir, char *out_wad, size_t wad_cap) {
    if (dm_try_exfat(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) return 0;
    if (dm_try_fat32(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) return 0;
    return 1;
}

int og_doom_extract_dev(const char *dev_path, const char *out_dir, char *out_wad, size_t wad_cap) {
    int fd = open(dev_path, O_RDONLY);
    if (fd < 0) return -1;
    uint8_t sec0[512];
    if (dm_pread_all(fd, sec0, 512, 0) != 0) { close(fd); return -2; }
    if (dm_try_vol(fd, 0, sec0, out_dir, out_wad, wad_cap) == 0) { close(fd); return 0; }

    if (sec0[510] == 0x55u && sec0[511] == 0xAAu) {
        int is_gpt = 0;
        for (int p = 0; p < 4; p++) {
            const uint8_t *pe = sec0 + 446 + p * 16;
            if (pe[4] == 0xEEu) { is_gpt = 1; continue; }
            uint32_t lba = dm_rd32(pe + 8);
            if (!pe[4] || !lba) continue;
            uint8_t vbr[512];
            uint64_t poff = (uint64_t)lba * 512ULL;
            if (dm_pread_all(fd, vbr, 512, poff) == 0 && dm_try_vol(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) {
                close(fd); return 0;
            }
        }
        if (is_gpt) {
            uint8_t hdr[512];
            if (dm_pread_all(fd, hdr, 512, 512) == 0 && memcmp(hdr, "EFI PART", 8) == 0) {
                uint64_t plba = dm_rd64(hdr + 72);
                uint32_t npart = dm_rd32(hdr + 80), esz = dm_rd32(hdr + 84);
                if (npart > 16u) npart = 16u;
                if (esz >= 128u && esz <= 512u) {
                    uint8_t ent[512];
                    for (uint32_t i = 0; i < npart; i++) {
                        if (dm_pread_all(fd, ent, esz, plba * 512ULL + (uint64_t)i * esz) != 0) break;
                        uint64_t flba = dm_rd64(ent + 32);
                        if (!flba) continue;
                        uint8_t vbr[512];
                        uint64_t poff = flba * 512ULL;
                        if (dm_pread_all(fd, vbr, 512, poff) == 0 && dm_try_vol(fd, poff, vbr, out_dir, out_wad, wad_cap) == 0) {
                            close(fd); return 0;
                        }
                    }
                }
            }
        }
    }
    close(fd);
    return 1;
}

static int dm_check_cached(const char *out_dir, char *out_wad, size_t wad_cap) {
    char binp[256];
    snprintf(binp, sizeof(binp), "%s/doom_fx3", out_dir);
    uint8_t m[4];
    int fd = open(binp, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t r = read(fd, m, 4); close(fd);
    if (r != 4 || m[0] != 0x7fu || m[1] != 'E' || m[2] != 'L' || m[3] != 'F') return -1;
    chmod(binp, 0755);

    static const char *const wads[3] = { "DOOM1.WAD", "DOOM.WAD", "DOOM2.WAD" };
    for (int i = 0; i < 3; i++) {
        snprintf(out_wad, wad_cap, "%s/%s", out_dir, wads[i]);
        fd = open(out_wad, O_RDONLY);
        if (fd < 0) continue;
        r = read(fd, m, 4); close(fd);
        if (r == 4 && (memcmp(m, "IWAD", 4) == 0 || memcmp(m, "PWAD", 4) == 0)) return 0;
    }
    return -1;
}

static int dm_scan_fx3_cards(const char *out_dir, char *out_wad, size_t wad_cap) {
    static const char *const prio[] = {
        "/dev/mmca", "/dev/mmcaa", "/dev/mmcb", "/dev/mmcba",
        "/dev/sxs_blk0", "/dev/sxs_blk1", "/dev/mmcblk0", "/dev/mmcblk0p1",
    };
    for (size_t i = 0; i < sizeof(prio) / sizeof(prio[0]); i++) {
        if (access(prio[i], R_OK) == 0 && og_doom_extract_dev(prio[i], out_dir, out_wad, wad_cap) == 0) return 0;
    }
    DIR *d = opendir("/dev");
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *n = de->d_name;
        if (strncmp(n, "mmc", 3) != 0 && strncmp(n, "sxs", 3) != 0 &&
            strncmp(n, "sd", 2) != 0 && strncmp(n, "ms", 2) != 0) continue;
        char path[128];
        snprintf(path, sizeof(path), "/dev/%s", n);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISBLK(st.st_mode) &&
            og_doom_extract_dev(path, out_dir, out_wad, wad_cap) == 0) {
            closedir(d); return 0;
        }
    }
    closedir(d);
    return -1;
}

int og_doom_stage_and_run(char *err_msg, size_t err_cap) {
    const char *out_dir = "/tmp_wbshd";
    char wad_path[256] = {0};
    if (dm_check_cached(out_dir, wad_path, sizeof(wad_path)) != 0) {
        if (dm_scan_fx3_cards(out_dir, wad_path, sizeof(wad_path)) != 0) {
            if (err_msg && err_cap) snprintf(err_msg, err_cap, "NO DOOM ON SD");
            return -1;
        }
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (err_msg && err_cap) snprintf(err_msg, err_cap, "DOOM FORK ERR");
        return -2;
    }
    if (pid == 0) {
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); if (dn > 2) close(dn); }
        int lf = open("/tmp_wbshd/doom_fx3.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); if (lf > 2) close(lf); }
        for (int fd = 3; fd < 64; fd++) close(fd);
        execl("/tmp_wbshd/doom_fx3", "doom_fx3", "-iwad", wad_path, (char *)NULL);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) break;
    }
    return 0;
}
