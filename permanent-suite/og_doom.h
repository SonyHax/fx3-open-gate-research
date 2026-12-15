#ifndef OG_DOOM_H
#define OG_DOOM_H

#include <stddef.h>

/* Scan raw SD/CFexpress block device (FAT32 or exFAT, raw/MBR/GPT) read-only for
 * DOOM_FX3 + DOOM1.WAD (or DOOM.WAD / DOOM2.WAD) and extract into out_dir.
 * Returns 0 on success (writes WAD path to out_wad), non-zero if not found / error. */
int og_doom_extract_dev(const char *dev_path, const char *out_dir, char *out_wad, size_t wad_cap);

/* Stage DOOM_FX3 + WAD into /tmp_wbshd/ RAM (reusing valid RAM cache if present)
 * and run DOOM synchronously until the user exits back to the FX3 camera.
 * On failure, writes a short OSD-ready message into err_msg and returns <0. */
int og_doom_stage_and_run(char *err_msg, size_t err_cap);

#endif /* OG_DOOM_H */
