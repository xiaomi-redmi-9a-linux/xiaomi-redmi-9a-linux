/*
 * reboot-mode.c — Reboot into Android bootloader (fastboot) or recovery on MT6765.
 *
 * The kernel's syscon-reboot-mode driver (10007000.toprgu:reboot-mode) listens
 * to LINUX_REBOOT_CMD_RESTART2 and writes BOOT_BOOTLOADER / BOOT_RECOVERY into
 * TOPRGU offset 0x24 before PSCI resets the SoC. BusyBox `reboot` only calls
 * RB_AUTOBOOT without a command string, so this helper issues SYS_reboot with
 * LINUX_REBOOT_CMD_RESTART2 directly.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <linux/reboot.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc != 2 || !argv[1][0]) {
        fprintf(stderr, "Usage: %s <fastboot|bootloader|recovery|charger>\n", argv[0]);
        return 1;
    }

    const char *arg = argv[1];
    if (strcmp(arg, "fastboot") == 0) {
        arg = "bootloader";
    }

    if (geteuid() != 0) {
        fprintf(stderr, "%s: must be run as root (or via doas)\n", argv[0]);
        return 1;
    }

    sync();
    sync();

    if (syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, arg) != 0) {
        fprintf(stderr, "reboot(%s) failed: %s\n", arg, strerror(errno));
        return 1;
    }
    return 0;
}
