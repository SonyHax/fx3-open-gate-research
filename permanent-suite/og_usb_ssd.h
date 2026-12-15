/* Sony ILME-FX3 (Ver. 7.02) Permanent USB-C 3.0 SSD Slot-2 Engine for /setting/opengated
 *
 * Triggered on-demand in Movie mode via 1.5s Trash (0x1f8) hold.
 * Camera boots 100% normal (stock Mac USB-C Mass Storage & USB-C charging untouched).
 * Rebooting / hibernation wake automatically resets USB-C back to factory stock.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* Read-only pre-flight check for `opengated --self-check` (0 = PASS, <0 = FAIL). */
int og_usb_ssd_selfcheck(int im_pid, char *diag, size_t diag_cap);

/* Arm USB-C 3.0 SuperSpeed Host (5V/900mA Source) + redirect Slot 2 (/nondev/rm2) -> /dev/sda (V90).
 * Returns 0 on success (writes concise uppercase pill text into out_msg), <0 on error. */
int og_usb_ssd_arm(int im_pid, char *out_msg, size_t out_cap);

/* Non-blocking check for enumerated /dev/sda USB drive.
 * Returns 1 if /dev/sda is present with size > 0 (sets *out_gb), else 0. */
int og_usb_ssd_check_drive(uint32_t *out_gb);
