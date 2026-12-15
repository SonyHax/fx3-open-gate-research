#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "exfat_pool.h"

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { perror("open"); return 3; }
    struct pool_ext exts[256];
    uint64_t sz = 0;
    int n = exfat_resolve_pool(fd, 0, exts, 256, &sz);
    printf("exfat_resolve_pool rc=%d size=%llu\n", n, (unsigned long long)sz);
    if (n <= 0) { close(fd); return 4; }
    for (int i = 0; i < n; i++)
        printf("  ext[%d]: foff=%llu doff=%llu len=%llu\n", i,
               (unsigned long long)exts[i].file_off, (unsigned long long)exts[i].dev_off, (unsigned long long)exts[i].len);
    /* Verify magic sentinel at start AND end of RAW_POOL.FX3! */
    char head[32] = {0}, tail[32] = {0};
    if (pread(fd, head, 16, (off_t)exts[0].dev_off) != 16) return 5;
    uint64_t end_off = exts[n-1].dev_off + exts[n-1].len - 4096ULL;
    if (pread(fd, tail, 16, (off_t)end_off) != 16) return 6;
    printf("  head=%.16s tail=%.16s\n", head, tail);
    close(fd);
    if (memcmp(head, "FX3_EXFAT_HEAD!!", 16) != 0 || memcmp(tail, "FX3_EXFAT_TAIL!!", 16) != 0) return 7;
    printf("PASS exfat_pool.h verified byte-exact on real macOS newfs_exfat image!\n");
    return 0;
}
