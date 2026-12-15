/*
 * probe_yuv_dmm.c — 100% READ-ONLY Live-View YUV & Histogram DMM Discovery Tool for Sony FX3 (7.02)
 *
 * ZERO WRITES to camera RAM, coprocessor RAM, or flash.
 * Reads the coprocessor DMM unit table (CP_DMM_G_UNITS_PTR = 0x013f8b30, 1408 x 80-byte objects)
 * via libsencore.so sen_dma_transfer (read-only) and samples every active 64 KB .. 4.5 MB pool twice
 * 150 ms apart via /dev/mem (O_RDONLY) to identify:
 *   1. Live-view preview YUV buffer(s) (changing frame-to-frame, UV centered around 128!)
 *   2. Hardware PQD_Histogram_YDET buffer(s)
 *
 * Known DmmCfg.bin candidate keys (shared between FX3 7.02 & FX6 6.02):
 *   0x551 (614,400 B = 640x480 YUV422), 0x57c / 0x14e (614,400 B),
 *   0x3f6 / 0x689 / 0x647 (3,317,760 B), 0x6f4 / 0x203 (2,793,472 B), 0x32e (262,144 B).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define CP_DMM_G_UNITS_PTR  0x013f8b30u
#define CP_DMM_N_OBJ        0x580u
#define CP_DMM_OBJ_SZ       0x50u
#define SAMPLE_BYTES        4096u

typedef int (*sen_dma_fn)(uint32_t cp_addr, uint64_t linux_phys, uint32_t size, uint32_t dir);
typedef int (*dmm_alloc_fn)(uint32_t size, uint32_t align, uint64_t *phys_out, void **virt_out);
typedef int (*dmm_free_fn)(void *virt);

static int sample_phys(int mfd, uint64_t phys, uint8_t *out, uint32_t len) {
    uint64_t pbase = phys & ~0xFFFULL;
    uint64_t poff  = phys &  0xFFFULL;
    size_t   mlen  = (size_t)((poff + len + 0xFFFULL) & ~0xFFFULL);
    void *m = mmap(NULL, mlen, PROT_READ, MAP_SHARED, mfd, (off_t)pbase);
    if (m == MAP_FAILED) return -1;
    memcpy(out, (const uint8_t *)m + poff, len);
    munmap(m, mlen);
    return 0;
}

int main(void) {
    const char *log_path = "/tmp/probe_yuv_dmm.log";
    FILE *fp = fopen("/av/probe_yuv_dmm.log", "w");
    if (!fp) fp = fopen(log_path, "w");
    if (!fp) fp = stdout;

    fprintf(fp, "# FX3 7.02 READ-ONLY LIVE-VIEW YUV DMM PROBE (0 writes)\n");
    void *lib = dlopen("/usr/lib/libsencore.so", RTLD_LAZY);
    if (!lib) {
        fprintf(fp, "ERR: dlopen libsencore.so failed: %s\n", dlerror());
        if (fp != stdout) fclose(fp);
        return 1;
    }
    sen_dma_fn   dma_xfer  = (sen_dma_fn)dlsym(lib, "sen_dma_transfer");
    dmm_alloc_fn dmm_alloc = (dmm_alloc_fn)dlsym(lib, "dmm_alloc");
    dmm_free_fn  dmm_free  = (dmm_free_fn)dlsym(lib, "dmm_free");
    if (!dma_xfer || !dmm_alloc || !dmm_free) {
        fprintf(fp, "ERR: missing libsencore symbols\n");
        if (fp != stdout) fclose(fp);
        return 2;
    }

    int mfd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (mfd < 0) {
        fprintf(fp, "ERR: open /dev/mem O_RDONLY failed\n");
        if (fp != stdout) fclose(fp);
        return 3;
    }

    uint64_t scratch_phys = 0;
    void    *scratch_virt = NULL;
    uint32_t pool_bytes = CP_DMM_N_OBJ * CP_DMM_OBJ_SZ;
    if (dmm_alloc(pool_bytes, 4096, &scratch_phys, &scratch_virt) != 0 || !scratch_virt) {
        fprintf(fp, "ERR: dmm_alloc scratch failed\n");
        close(mfd);
        if (fp != stdout) fclose(fp);
        return 4;
    }

    /* Read g_units pointer (u32 @ CP_DMM_G_UNITS_PTR) then read entire 1408-object DMM pool */
    uint32_t g_units_cp = 0;
    if (dma_xfer(CP_DMM_G_UNITS_PTR, scratch_phys, 4, 0) != 0) {
        fprintf(fp, "ERR: dma_xfer g_units_ptr failed\n");
        goto done;
    }
    memcpy(&g_units_cp, scratch_virt, 4);
    fprintf(fp, "g_units_cp = 0x%08x\n", g_units_cp);

    if (dma_xfer(g_units_cp, scratch_phys, pool_bytes, 0) != 0) {
        fprintf(fp, "ERR: dma_xfer pool failed\n");
        goto done;
    }

    const uint8_t *pool = (const uint8_t *)scratch_virt;
    typedef struct { uint32_t idx, key, size; uint64_t phys; uint8_t s1[SAMPLE_BYTES]; } cand_t;
    cand_t *cands = calloc(256, sizeof(cand_t));
    int nc = 0;

    for (uint32_t i = 0; i < CP_DMM_N_OBJ && nc < 256; i++) {
        const uint8_t *obj = pool + i * CP_DMM_OBJ_SZ;
        uint32_t key  = 0, phys32 = 0, size = 0;
        memcpy(&key,    obj + 0x04, 4);
        memcpy(&phys32, obj + 0x10, 4);
        memcpy(&size,   obj + 0x14, 4);
        if (phys32 < 0x40000000u || size < 0x10000u || size > 0x480000u) continue;
        if (sample_phys(mfd, (uint64_t)phys32, cands[nc].s1, SAMPLE_BYTES) == 0) {
            cands[nc].idx  = i;
            cands[nc].key  = key;
            cands[nc].size = size;
            cands[nc].phys = (uint64_t)phys32;
            nc++;
        }
    }

    /* Wait 150 ms (~4-9 live-view frames) and re-sample to spot live-updating buffers! */
    usleep(150000);

    uint8_t s2[SAMPLE_BYTES];
    fprintf(fp, "Scanned %d active 64KB..4.5MB DMM pools; live-changing candidates:\n", nc);
    fprintf(fp, "%-5s %-6s %-10s %-10s %-8s %-8s %-8s\n", "IDX", "KEY", "PHYS", "SIZE", "DELTA%", "MEAN", "UV128%");
    for (int k = 0; k < nc; k++) {
        if (sample_phys(mfd, cands[k].phys, s2, SAMPLE_BYTES) != 0) continue;
        uint32_t diff = 0, sum = 0, near128 = 0;
        for (uint32_t j = 0; j < SAMPLE_BYTES; j++) {
            if (s2[j] != cands[k].s1[j]) diff++;
            sum += s2[j];
            if (s2[j] >= 104 && s2[j] <= 152) near128++;
        }
        if (diff > 32) {
            fprintf(fp, "%-5u 0x%04x 0x%08llx %-10u %5.1f%%   %5.1f    %5.1f%%\n",
                    cands[k].idx, cands[k].key, (unsigned long long)cands[k].phys,
                    cands[k].size, (diff * 100.0) / SAMPLE_BYTES,
                    (double)sum / SAMPLE_BYTES, (near128 * 100.0) / SAMPLE_BYTES);
        }
    }
    free(cands);

done:
    dmm_free(scratch_virt);
    close(mfd);
    if (fp != stdout) fclose(fp);
    return 0;
}
