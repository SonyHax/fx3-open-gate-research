/* Sony ILME-FX3 (Ver. 7.02) Permanent USB-C 3.0 SSD Slot-2 Engine for /setting/opengated
 *
 * Hardware-verified on live FX3 7.02 (C0002/C0003.MP4 4K 10-bit 4:2:2 XAVC HS @ 113 Mbps):
 *   1. Ensures Sony stock USB3 Host + SCSI kmods are loaded from /usr/kmod/ (cold-boot safe).
 *   2. Wakes f10c0000.usb (power/control="on") + sets /dev/usb/buspwr role=2 (5V/900mA Source).
 *   3. Sends STOP (0xe304) -> SET_SPEED=6 (0x4001e30c) -> START_HOST (0xe306) to /dev/usb/otgcore:
 *      direct open() if free, else 2ms PTRACE_SYSCALL remote ioctl on im.elf's own otgcore FD.
 *   4. Redirects Slot 2 (/nondev/rm2, MCFG ID=0x1010) devinfo entry in im.elf's live
 *      libInfraMediaCommon.so RAM -> mcmn_drv_scsi_open + byte-verified 5-instruction RAM patch
 *      (direct "/dev/sda" open, 1 MB DMA, V90 720 Mbps, SDXC 0x8202).
 *   5. Leaves Slot 1 (/nondev/rm3), root[/nondev/rm2] hotplug, and dummy SD card 100% untouched.
 */
#define _GNU_SOURCE
#include "og_usb_ssd.h"

#include <ctype.h>
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PTRACE_O_TRACESYSGOOD
#define PTRACE_O_TRACESYSGOOD 1
#endif
#ifndef NT_PRSTATUS
#define NT_PRSTATUS 1
#endif
#ifndef PTRACE_GETREGSET
#define PTRACE_GETREGSET 0x4204
#define PTRACE_SETREGSET 0x4205
#endif
#ifndef __NR_ioctl
#define __NR_ioctl 29
#endif

#define USB_PWR_CTRL_PATH \
    "/sys/devices/platform/soc/f1080000.usbs/f10c0000.usb/power/control"

#define OTGCORE_IOCTL_STOP        0xe304UL
#define OTGCORE_IOCTL_START_HOST  0xe306UL
#define OTGCORE_IOCTL_SET_SPEED   0x4001e30cUL
#define BUSPWR_IOCTL_SET_ROLE     0xf20dUL

/* Verified FX3 7.02 libInfraMediaConfig.so + libInfraMediaCommon.so offsets */
#define MCFG_SINGLETON_PTR_OFF    0x0001c478ULL
#define MCMN_DEVINFO_PTR_OFF      0x00072520ULL
#define MCMN_DEVINFO_CNT_OFF      0x0007250cULL
#define MCMN_FN_SCSI_OPEN_OFF     0x0003e4f8ULL

/* Byte-verified 5-instruction RAM patch inside mcmn_drv_scsi_open */
#define MCMN_PATCH_ADRP_OFF       0x0003e564ULL
#define MCMN_PATCH_ADRP_ORIG      0xf9403660u
#define MCMN_PATCH_ADRP_NEW       0x90000096u

#define MCMN_PATCH_ADD_OFF        0x0003e570ULL
#define MCMN_PATCH_ADD_ORIG       0xf9400016u
#define MCMN_PATCH_ADD_NEW        0x91025ed6u

#define MCMN_PATCH_XFER_OFF       0x0003e6f8ULL
#define MCMN_PATCH_XFER_ORIG      0xd2a00040u
#define MCMN_PATCH_XFER_NEW       0xd2a00200u

#define MCMN_PATCH_SPD_OFF        0x0003e708ULL
#define MCMN_PATCH_SPD_ORIG       0x52800061u
#define MCMN_PATCH_SPD_NEW        0x52805a01u

#define MCMN_PATCH_TYPE_OFF       0x0003e730ULL
#define MCMN_PATCH_TYPE_ORIG      0x52906000u
#define MCMN_PATCH_TYPE_NEW       0x52904040u

struct ssd_aarch64_regs {
    uint64_t regs[31];
    uint64_t sp;
    uint64_t pc;
    uint64_t pstate;
};

static int mem_rd(int fd, uint64_t va, void *buf, size_t n) {
    return (fd >= 0 && pread(fd, buf, n, (off_t)va) == (ssize_t)n) ? 0 : -1;
}
static int mem_wr(int fd, uint64_t va, const void *buf, size_t n) {
    return (fd >= 0 && pwrite(fd, buf, n, (off_t)va) == (ssize_t)n) ? 0 : -1;
}
static int mem_rd32(int fd, uint64_t va, uint32_t *v) { return mem_rd(fd, va, v, 4); }
static int mem_rd64(int fd, uint64_t va, uint64_t *v) { return mem_rd(fd, va, v, 8); }
static int mem_wr32(int fd, uint64_t va, uint32_t v)  { return mem_wr(fd, va, &v, 4); }
static int mem_wr64(int fd, uint64_t va, uint64_t v)  { return mem_wr(fd, va, &v, 8); }

static int mem_rd_cstr(int fd, uint64_t va, char *out, size_t cap) {
    if (va < 0x10000ULL || cap < 2) return -1;
    memset(out, 0, cap);
    if (pread(fd, out, cap - 1, (off_t)va) <= 0) return -1;
    out[cap - 1] = '\0';
    return 0;
}

static int find_im_libs(int im_pid, uint64_t *out_mcmn, uint64_t *out_mcfg) {
    *out_mcmn = 0;
    *out_mcfg = 0;
    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/maps", im_pid);
    FILE *f = fopen(mp, "r");
    if (!f) return -1;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        unsigned long long s = 0, e = 0, off = 0;
        char perms[8];
        if (sscanf(line, "%llx-%llx %7s %llx", &s, &e, perms, &off) != 4) continue;
        if (off != 0 || perms[2] != 'x') continue;
        if (!*out_mcmn && strstr(line, "libInfraMediaCommon.so")) *out_mcmn = (uint64_t)s;
        if (!*out_mcfg && strstr(line, "libInfraMediaConfig.so")) *out_mcfg = (uint64_t)s;
    }
    fclose(f);
    return (*out_mcmn != 0) ? 0 : -2;
}

static int kmod_is_loaded(const char *mod_name) {
    FILE *f = fopen("/proc/modules", "r");
    if (!f) return 0;
    char line[256];
    size_t nlen = strlen(mod_name);
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, mod_name, nlen) == 0 && (line[nlen] == ' ' || line[nlen] == '\t')) {
            found = 1;
            break;
        }
    }
    fclose(f);
    return found;
}

static void ensure_usb_scsi_kmods(void) {
    static const struct { const char *file; const char *name; } mods[] = {
        { "xhci-hcd.ko",      "xhci_hcd"      },
        { "xhci-plat-hcd.ko", "xhci_plat_hcd" },
        { "usb_current.ko",   "usb_current"   },
        { "usb_buspwr.ko",    "usb_buspwr"    },
        { "scsi_mod.ko",      "scsi_mod"      },
        { "sd_mod.ko",        "sd_mod"        },
        { "usb-storage.ko",   "usb_storage"   },
    };
    for (size_t i = 0; i < sizeof(mods) / sizeof(mods[0]); i++) {
        if (kmod_is_loaded(mods[i].name)) continue;
        char path[96];
        snprintf(path, sizeof(path), "/usr/kmod/%s", mods[i].file);
        int fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < 4 * 1024 * 1024) {
            void *buf = malloc((size_t)st.st_size);
            if (buf) {
                ssize_t got = read(fd, buf, (size_t)st.st_size);
                if (got == (ssize_t)st.st_size) {
                    (void)syscall(SYS_init_module, buf, (unsigned long)st.st_size, "");
                }
                free(buf);
            }
        }
        close(fd);
    }
}

static int write_sysfs_str(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t n = write(fd, val, strlen(val));
    close(fd);
    return (n > 0) ? 0 : -2;
}

static int find_im_otgcore_fd(int im_pid) {
    char fddir[64];
    snprintf(fddir, sizeof(fddir), "/proc/%d/fd", im_pid);
    DIR *fd_d = opendir(fddir);
    if (!fd_d) return -1;
    int found = -1;
    struct dirent *fde;
    while ((fde = readdir(fd_d)) != NULL) {
        if (fde->d_name[0] < '0' || fde->d_name[0] > '9') continue;
        char lp[96], dst[128];
        snprintf(lp, sizeof(lp), "%s/%s", fddir, fde->d_name);
        ssize_t n = readlink(lp, dst, sizeof(dst) - 1);
        if (n > 0) {
            dst[n] = '\0';
            if (strstr(dst, "otgcore")) {
                found = atoi(fde->d_name);
                break;
            }
        }
    }
    closedir(fd_d);
    return found;
}

static uint64_t find_im_svc0_addr(int im_pid, int fd_mem) {
    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/maps", im_pid);
    FILE *f = fopen(mp, "r");
    if (!f) return 0;
    char line[512];
    uint64_t svc_va = 0;
    uint32_t buf[1024];
    while (fgets(line, sizeof(line), f)) {
        if (!strstr(line, " r-xp ")) continue;
        if (!strstr(line, "libc-") && !strstr(line, "libc.so")) continue;
        unsigned long long s = 0, e = 0;
        if (sscanf(line, "%llx-%llx", &s, &e) != 2 || e <= s) continue;
        uint64_t scan_end = s + 256ULL * 1024ULL;
        if (scan_end > e) scan_end = e;
        for (uint64_t va = s; va + sizeof(buf) <= scan_end; va += sizeof(buf)) {
            if (mem_rd(fd_mem, va, buf, sizeof(buf)) != 0) break;
            for (size_t i = 0; i < sizeof(buf) / 4u; i++) {
                if (buf[i] == 0xd4000001u) {
                    svc_va = va + (uint64_t)i * 4ULL;
                    break;
                }
            }
            if (svc_va) break;
        }
        if (svc_va) break;
    }
    fclose(f);
    return svc_va;
}

static int ptrace_run_ioctl(pid_t tid, uint64_t svc_va, const struct ssd_aarch64_regs *base_regs,
                            int fd, unsigned long req, uint64_t arg, long *out_ret) {
    struct ssd_aarch64_regs r = *base_regs;
    r.pc = svc_va;
    r.regs[0] = (uint64_t)(int64_t)fd;
    r.regs[1] = (uint64_t)req;
    r.regs[2] = arg;
    r.regs[8] = (uint64_t)__NR_ioctl;
    struct iovec iov = { .iov_base = &r, .iov_len = sizeof(r) };
    if (ptrace(PTRACE_SETREGSET, tid, (void *)(uintptr_t)NT_PRSTATUS, &iov) != 0) return -1;

    for (int phase = 0; phase < 2; phase++) {
        int sig = 0;
        for (int guard = 0; guard < 16; guard++) {
            if (ptrace(PTRACE_SYSCALL, tid, NULL, (void *)(uintptr_t)sig) != 0) return -2;
            int st = 0;
            if (waitpid(tid, &st, __WALL) < 0) return -3;
            if (!WIFSTOPPED(st)) return -4;
            int ws = WSTOPSIG(st);
            if (ws == (SIGTRAP | 0x80)) break;
            sig = (ws == SIGSTOP || ws == SIGTRAP) ? 0 : ws;
        }
    }
    if (ptrace(PTRACE_GETREGSET, tid, (void *)(uintptr_t)NT_PRSTATUS, &iov) != 0) return -5;
    if (out_ret) *out_ret = (long)(int64_t)r.regs[0];
    return 0;
}

static int remote_otgcore_start_host(int im_pid, int fd_mem, int im_fd) {
    uint64_t svc_va = find_im_svc0_addr(im_pid, fd_mem);
    if (!svc_va) return -10;

    pid_t chosen = -1;
    struct ssd_aarch64_regs orig_regs;
    memset(&orig_regs, 0, sizeof(orig_regs));
    int was_erestart = 0;

    char taskdir[64];
    snprintf(taskdir, sizeof(taskdir), "/proc/%d/task", im_pid);
    DIR *td = opendir(taskdir);
    pid_t cand[24];
    int ncand = 0;
    if (td) {
        struct dirent *de;
        while ((de = readdir(td)) != NULL && ncand < 24) {
            if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
            pid_t t = (pid_t)atoi(de->d_name);
            if (t > 1) cand[ncand++] = t;
        }
        closedir(td);
    }
    if (ncand == 0) cand[ncand++] = (pid_t)im_pid;

    for (int pass = 0; pass < 2 && chosen < 0; pass++) {
        for (int i = 0; i < ncand; i++) {
            pid_t t = cand[i];
            if (ptrace(PTRACE_ATTACH, t, NULL, NULL) != 0) continue;
            int st = 0;
            if (waitpid(t, &st, __WALL) < 0 || !WIFSTOPPED(st)) {
                ptrace(PTRACE_DETACH, t, NULL, NULL);
                continue;
            }
            struct ssd_aarch64_regs rr;
            struct iovec iov = { .iov_base = &rr, .iov_len = sizeof(rr) };
            if (ptrace(PTRACE_GETREGSET, t, (void *)(uintptr_t)NT_PRSTATUS, &iov) != 0) {
                ptrace(PTRACE_DETACH, t, NULL, NULL);
                continue;
            }
            int64_t x0 = (int64_t)rr.regs[0];
            int er = (x0 <= -512 && x0 >= -516);
            if (pass == 0 && er) {
                ptrace(PTRACE_DETACH, t, NULL, NULL);
                continue;
            }
            chosen = t;
            orig_regs = rr;
            was_erestart = er;
            break;
        }
    }
    if (chosen < 0) return -11;

    (void)ptrace(PTRACE_SETOPTIONS, chosen, NULL, (void *)(uintptr_t)PTRACE_O_TRACESYSGOOD);

    uint64_t scratch = (orig_regs.sp - 128ULL) & ~15ULL;
    uint8_t saved[16], payload[16];
    memset(saved, 0, sizeof(saved));
    memset(payload, 0, sizeof(payload));
    payload[0] = 6u;
    long r0 = -1, r1 = -1, r2 = -1;
    int rc = -12;
    if (mem_rd(fd_mem, scratch, saved, sizeof(saved)) == 0 &&
        mem_wr(fd_mem, scratch, payload, sizeof(payload)) == 0) {
        int e0 = ptrace_run_ioctl(chosen, svc_va, &orig_regs, im_fd, OTGCORE_IOCTL_STOP, 0ULL, &r0);
        int e1 = (e0 == 0) ? ptrace_run_ioctl(chosen, svc_va, &orig_regs, im_fd, OTGCORE_IOCTL_SET_SPEED, scratch, &r1) : -1;
        int e2 = (e1 == 0) ? ptrace_run_ioctl(chosen, svc_va, &orig_regs, im_fd, OTGCORE_IOCTL_START_HOST, 0ULL, &r2) : -1;
        (void)mem_wr(fd_mem, scratch, saved, sizeof(saved));
        rc = (e0 == 0 && e1 == 0 && e2 == 0 && r2 == 0) ? 0 : -13;
    }

    if (was_erestart) orig_regs.regs[0] = (uint64_t)(int64_t)-4;
    struct iovec iov = { .iov_base = &orig_regs, .iov_len = sizeof(orig_regs) };
    (void)ptrace(PTRACE_SETREGSET, chosen, (void *)(uintptr_t)NT_PRSTATUS, &iov);
    (void)ptrace(PTRACE_DETACH, chosen, NULL, NULL);
    return rc;
}

static void discover_slot2_path(int fd_mem, uint64_t mcfg_base, char *out_path, size_t cap) {
    snprintf(out_path, cap, "/nondev/rm2");
    if (!mcfg_base) return;
    uint64_t ins = 0, tbl = 0;
    if (mem_rd64(fd_mem, mcfg_base + MCFG_SINGLETON_PTR_OFF, &ins) != 0 || ins < 0x10000ULL ||
        mem_rd64(fd_mem, ins + 0x18ULL, &tbl) != 0 || tbl < 0x10000ULL) return;
    for (int i = 0; i < 16; i++) {
        uint64_t ent = tbl + (uint64_t)i * 0x110ULL;
        uint32_t mid = 0xffffu;
        char path[24];
        memset(path, 0, sizeof(path));
        if (mem_rd32(fd_mem, ent + 0x00ULL, &mid) != 0) continue;
        if (mid == 0x1010u && mem_rd(fd_mem, ent + 0x08ULL, path, 20) == 0 && path[0] == '/') {
            path[20] = '\0';
            snprintf(out_path, cap, "%s", path);
            return;
        }
    }
}

static const struct { uint64_t off; uint32_t orig; uint32_t repl; } g_scsi_patches[5] = {
    { MCMN_PATCH_ADRP_OFF, MCMN_PATCH_ADRP_ORIG, MCMN_PATCH_ADRP_NEW },
    { MCMN_PATCH_ADD_OFF,  MCMN_PATCH_ADD_ORIG,  MCMN_PATCH_ADD_NEW  },
    { MCMN_PATCH_XFER_OFF, MCMN_PATCH_XFER_ORIG, MCMN_PATCH_XFER_NEW },
    { MCMN_PATCH_SPD_OFF,  MCMN_PATCH_SPD_ORIG,  MCMN_PATCH_SPD_NEW  },
    { MCMN_PATCH_TYPE_OFF, MCMN_PATCH_TYPE_ORIG, MCMN_PATCH_TYPE_NEW },
};

static int patch_slot2_in_ram(int fd_mem, uint64_t mcmn_base, uint64_t mcfg_base) {
    char slot2_path[24];
    discover_slot2_path(fd_mem, mcfg_base, slot2_path, sizeof(slot2_path));

    uint64_t dev_arr = 0;
    uint32_t dev_cnt = 0;
    if (mem_rd64(fd_mem, mcmn_base + MCMN_DEVINFO_PTR_OFF, &dev_arr) != 0 ||
        mem_rd32(fd_mem, mcmn_base + MCMN_DEVINFO_CNT_OFF, &dev_cnt) != 0 ||
        dev_arr < 0x10000ULL || dev_cnt > 128u) {
        return -20;
    }

    uint64_t fn_scsi_open = mcmn_base + MCMN_FN_SCSI_OPEN_OFF;
    int dev_patched = 0;
    for (uint32_t i = 0; i < dev_cnt; i++) {
        uint64_t ent = dev_arr + (uint64_t)i * 0x20ULL;
        uint64_t name_ptr = 0;
        if (mem_rd64(fd_mem, ent, &name_ptr) != 0) continue;
        char name[32];
        if (mem_rd_cstr(fd_mem, name_ptr, name, sizeof(name)) != 0) continue;
        if (strcmp(name, slot2_path) == 0) {
            if (mem_wr64(fd_mem, ent + 0x18ULL, fn_scsi_open) == 0) dev_patched++;
        }
    }
    if (dev_patched < 1) return -21;

    for (int i = 0; i < 5; i++) {
        uint32_t cur = 0;
        if (mem_rd32(fd_mem, mcmn_base + g_scsi_patches[i].off, &cur) != 0) return -22;
        if (cur == g_scsi_patches[i].repl) continue;
        if (cur != g_scsi_patches[i].orig) return -23;
        if (mem_wr32(fd_mem, mcmn_base + g_scsi_patches[i].off, g_scsi_patches[i].repl) != 0) return -24;
    }
    return 0;
}

int og_usb_ssd_check_drive(uint32_t *out_gb) {
    if (out_gb) *out_gb = 0;
    int fd = open("/dev/sda", O_RDONLY);
    if (fd < 0) return 0;
    uint64_t bytes = 0;
    int ok = (ioctl(fd, BLKGETSIZE64, &bytes) == 0 && bytes > 0);
    close(fd);
    if (!ok) return 0;
    if (out_gb) *out_gb = (uint32_t)((bytes + (1ULL << 29)) >> 30);
    return 1;
}

int og_usb_ssd_selfcheck(int im_pid, char *diag, size_t diag_cap) {
    uint64_t mcmn = 0, mcfg = 0;
    if (find_im_libs(im_pid, &mcmn, &mcfg) != 0) {
        snprintf(diag, diag_cap, "no_mcmn");
        return -1;
    }
    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/mem", im_pid);
    int fd = open(mp, O_RDONLY);
    if (fd < 0) {
        snprintf(diag, diag_cap, "no_im_mem");
        return -2;
    }
    int ok5 = 0;
    for (int i = 0; i < 5; i++) {
        uint32_t cur = 0;
        if (mem_rd32(fd, mcmn + g_scsi_patches[i].off, &cur) == 0 &&
            (cur == g_scsi_patches[i].orig || cur == g_scsi_patches[i].repl)) {
            ok5++;
        }
    }
    char slot2[24];
    discover_slot2_path(fd, mcfg, slot2, sizeof(slot2));
    uint64_t svc = find_im_svc0_addr(im_pid, fd);
    close(fd);
    snprintf(diag, diag_cap, "mcmn=0x%llx slot2=%s guards=%d/5 svc=0x%llx",
             (unsigned long long)mcmn, slot2, ok5, (unsigned long long)svc);
    return (ok5 == 5 && svc != 0) ? 0 : -3;
}

/* Keep direct buspwr / otgcore FDs open for the duration of the shoot so kernel release()
 * handlers never tear down 5V/900mA Source VBUS or SuperSpeed Host mode. */
static int g_held_bp_fd = -1;
static int g_held_otg_fd = -1;

int og_usb_ssd_arm(int im_pid, char *out_msg, size_t out_cap) {
    uint64_t mcmn = 0, mcfg = 0;
    if (find_im_libs(im_pid, &mcmn, &mcfg) != 0) {
        snprintf(out_msg, out_cap, "USB SSD ERR: NO LIBS");
        return -1;
    }
    char mp[64];
    snprintf(mp, sizeof(mp), "/proc/%d/mem", im_pid);
    int fd_mem = open(mp, O_RDWR);
    if (fd_mem < 0) {
        snprintf(out_msg, out_cap, "USB SSD ERR: MEM");
        return -2;
    }

    /* 1. Cold-boot safety: ensure all 7 Sony USB3 Host + SCSI kmods are loaded */
    ensure_usb_scsi_kmods();

    /* 2. Wake USB3 controller + enable 5V/900mA Source VBUS */
    (void)write_sysfs_str(USB_PWR_CTRL_PATH, "on");
    if (g_held_bp_fd < 0) g_held_bp_fd = open("/dev/usb/buspwr", O_RDWR);
    if (g_held_bp_fd >= 0) {
        (void)ioctl(g_held_bp_fd, BUSPWR_IOCTL_SET_ROLE, 2UL);
    }
    usleep(300000u);

    /* 3. Start SuperSpeed USB 3.0 Host (direct open if free, else remote ioctl on im.elf FD) */
    int host_rc = -1;
    if (g_held_otg_fd < 0) g_held_otg_fd = open("/dev/usb/otgcore", O_RDWR);
    if (g_held_otg_fd >= 0) {
        (void)ioctl(g_held_otg_fd, OTGCORE_IOCTL_STOP);
        uint8_t mode = 6u;
        (void)ioctl(g_held_otg_fd, OTGCORE_IOCTL_SET_SPEED, &mode);
        host_rc = ioctl(g_held_otg_fd, OTGCORE_IOCTL_START_HOST);
    } else {
        int im_otg_fd = find_im_otgcore_fd(im_pid);
        if (im_otg_fd >= 0) {
            host_rc = remote_otgcore_start_host(im_pid, fd_mem, im_otg_fd);
        }
    }
    if (host_rc != 0) {
        close(fd_mem);
        snprintf(out_msg, out_cap, "USB SSD ERR: HOST %d", host_rc);
        return -3;
    }

    /* 4. Patch Slot 2 (/nondev/rm2) -> direct /dev/sda (1MB DMA, SDXC, V90) in RAM */
    int prc = patch_slot2_in_ram(fd_mem, mcmn, mcfg);
    close(fd_mem);
    if (prc != 0) {
        snprintf(out_msg, out_cap, "USB SSD ERR: SLOT %d", prc);
        return prc;
    }

    uint32_t gb = 0;
    if (og_usb_ssd_check_drive(&gb)) {
        snprintf(out_msg, out_cap, "SSD READY: %u GB", gb);
    } else {
        snprintf(out_msg, out_cap, "USB-C SSD HOST ON");
    }
    return 0;
}
