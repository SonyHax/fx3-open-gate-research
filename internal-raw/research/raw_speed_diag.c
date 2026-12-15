/* FX3 7.02 Internal RAW — 0.5s Diagnostic:
 *   1. Cached anon RAM 3-core NEON flog10 speed vs /dev/mem (0x48227bd80) 3-core NEON speed!
 *   2. /proc/self/pagemap physical contiguity of 24MB mlock'd cached Linux RAM (can /dev/pcidma DMA into it?)
 *   3. Exact pre-allocated O_DIRECT write speed (12.84MB & 5.13MB) on /tmp_wbshd/nvme_p1 (CFexpress FAT32)!
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>
#include "flog10_neon.h"

static uint64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

struct jarg { const uint16_t *src; uint8_t *dst; uint32_t y0, nr; int cpu; };
static void *jfn(void *a) {
    struct jarg *j = (struct jarg *)a;
    cpu_set_t cs; CPU_ZERO(&cs); CPU_SET(j->cpu, &cs);
    (void)sched_setaffinity(0, sizeof(cs), &cs);
    for (uint32_t r = 0; r < j->nr; r++) {
        uint32_t y = j->y0 + r;
        flog10_pack_row(j->src + (size_t)y * FX3_RAW_STRIDE_W, FX3_RAW_VALID_W,
                        j->dst + (size_t)y * FX3_RAW_ROW_PACKED);
    }
    return NULL;
}

static double bench_3core(const uint16_t *src, uint8_t *dst, const int cpus[3]) {
    pthread_t ts[3]; struct jarg ja[3];
    uint32_t r0 = 802u, r1 = 802u, r2 = FX3_RAW_VALID_H - 1604u; /* 802 + 802 + 804 = 2408 */
    uint32_t ys[3] = { 0u, r0, r0 + r1 }, ns[3] = { r0, r1, r2 };
    uint64_t t0 = mono_us();
    for (int i = 0; i < 3; i++) {
        ja[i] = (struct jarg){ src, dst, ys[i], ns[i], cpus[i] };
        if (i > 0) pthread_create(&ts[i], NULL, jfn, &ja[i]);
    }
    jfn(&ja[0]);
    for (int i = 1; i < 3; i++) pthread_join(ts[i], NULL);
    return (double)(mono_us() - t0) / 1000.0;
}

int main(void) {
    FILE *out = fopen("/tmp_wbshd/raw_speed_diag.txt", "w");
    if (!out) return 1;

    cpu_set_t cs; CPU_ZERO(&cs);
    (void)sched_getaffinity(0, sizeof(cs), &cs);
    int cpus[4], nc = 0;
    for (int i = 0; i < 4; i++) if (CPU_ISSET(i, &cs)) cpus[nc++] = i;
    fprintf(out, "allowed_cpus(%d):", nc);
    for (int i = 0; i < nc; i++) fprintf(out, " %d", cpus[i]);
    fprintf(out, "\n");
    if (nc < 3) { cpus[0]=0; cpus[1]=1; cpus[2]=2; }

    /* 1. Cached Linux anon RAM 3-core NEON flog10 speed + /proc/self/pagemap contiguity! */
    const size_t src_sz = (size_t)FX3_RAW_STRIDE_W * FX3_RAW_VALID_H * 2u; /* 20.65 MB */
    uint16_t *anon_src = NULL; uint8_t *anon_dst = NULL;
    if (posix_memalign((void **)&anon_src, 4096u, src_sz) == 0 &&
        posix_memalign((void **)&anon_dst, 4096u, FX3_DNG_FILE_BYTES) == 0) {
        memset(anon_src, 0x12, src_sz);
        memset(anon_dst, 0x00, FX3_DNG_FILE_BYTES);
        double ms1 = bench_3core(anon_src, anon_dst, cpus);
        double ms2 = bench_3core(anon_src, anon_dst, cpus);
        fprintf(out, "cached_anon_ram_3core_neon_flog10: run1=%.2fms run2=%.2fms (20.65MB -> 12.83MB)\n", ms1, ms2);

        /* Check /proc/self/pagemap physical contiguity! */
        int pm = open("/proc/self/pagemap", O_RDONLY);
        if (pm >= 0) {
            size_t npg = src_sz / 4096u;
            uint64_t *ents = malloc(npg * 8u);
            uintptr_t va = (uintptr_t)anon_src;
            ssize_t got = pread(pm, ents, npg * 8u, (off_t)((va / 4096u) * 8u));
            close(pm);
            if (got == (ssize_t)(npg * 8u)) {
                uint64_t prev_pfn = 0, run = 0, max_run = 0, n_runs = 0, ge64k = 0;
                uint64_t first_phys = 0;
                for (size_t i = 0; i < npg; i++) {
                    uint64_t pfn = (ents[i] & (1ULL << 63)) ? (ents[i] & ((1ULL << 55) - 1ULL)) : 0ULL;
                    if (i == 0) first_phys = pfn << 12;
                    if (pfn && pfn == prev_pfn + 1ULL) { run++; }
                    else {
                        if (run > max_run) max_run = run;
                        if (run >= 16ULL) ge64k += run;
                        run = pfn ? 1ULL : 0ULL;
                        if (pfn) n_runs++;
                    }
                    prev_pfn = pfn;
                }
                if (run > max_run) max_run = run;
                if (run >= 16ULL) ge64k += run;
                fprintf(out, "pagemap(20.65MB): first_phys=0x%llx n_runs=%llu max_run=%lluKB pages_in_>=64KB_runs=%llu/%zu\n",
                        (unsigned long long)first_phys, (unsigned long long)n_runs,
                        (unsigned long long)(max_run * 4ULL), (unsigned long long)ge64k, npg);
            }
            free(ents);
        }

        /* 2. Mount CFexpress /tmp_wbshd/nvme_p1 and measure REAL pre-allocated O_DIRECT write speed! */
        struct stat st;
        if (stat("/dev/nvme0n1", &st) == 0) {
            int cfd = open("/dev/nvme0n1", O_RDWR);
            if (cfd >= 0) {
                (void)ioctl(cfd, BLKRRPART, 0);
                close(cfd);
                usleep(50000u);
            }
            unlink("/tmp_wbshd/nvme_p1");
            (void)mknod("/tmp_wbshd/nvme_p1", S_IFBLK | 0600, makedev(major(st.st_rdev), minor(st.st_rdev) + 1u));
            mkdir("/tmp_wbshd/cfe", 0755);
            (void)umount2("/tmp_wbshd/cfe", 0);
            if (mount("/tmp_wbshd/nvme_p1", "/tmp_wbshd/cfe", "vfat", MS_NOATIME | MS_NODIRATIME, "shortname=mixed") == 0) {
                const char *tp = "/tmp_wbshd/cfe/_spd_diag.tmp";
                int tf = open(tp, O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT, 0644);
                if (tf >= 0) {
                    uint64_t t0 = mono_us();
                    ssize_t w1 = write(tf, anon_dst, FX3_DNG_FILE_BYTES);
                    uint64_t dt_new = mono_us() - t0;

                    /* Now overwrite ALREADY-ALLOCATED 12.84MB 4 times via O_DIRECT pwrite! */
                    uint64_t t1 = mono_us();
                    int ok_pre = 0;
                    for (int k = 0; k < 4; k++) {
                        if (pwrite(tf, anon_dst, FX3_DNG_FILE_BYTES, 0) == (ssize_t)FX3_DNG_FILE_BYTES) ok_pre++;
                    }
                    uint64_t dt_pre = mono_us() - t1;
                    close(tf);
                    unlink(tp);

                    double pre_ms = ok_pre ? ((double)dt_pre / 1000.0 / ok_pre) : 0.0;
                    double pre_mbs = (pre_ms > 0.1) ? ((double)FX3_DNG_FILE_BYTES / 1048576.0 / (pre_ms / 1000.0)) : 0.0;
                    fprintf(out, "cfe_vfat_odirect: new_12.8MB=%.1fms (w=%zd)  prealloc_12.8MB=%.1fms (%.1f MB/s, ok=%d/4)\n",
                            (double)dt_new / 1000.0, w1, pre_ms, pre_mbs, ok_pre);
                } else {
                    fprintf(out, "cfe_vfat_odirect: open failed errno=%d\n", errno);
                }
                sync();
                (void)umount2("/tmp_wbshd/cfe", 0);
            } else {
                fprintf(out, "cfe_vfat_mount failed errno=%d\n", errno);
            }
        }
        free(anon_src); free(anon_dst);
    }

    fflush(out); fsync(fileno(out)); fclose(out);
    return 0;
}
