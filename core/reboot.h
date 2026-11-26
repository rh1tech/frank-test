/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * reboot.h — the one way this firmware restarts the chip.
 */
#ifndef REBOOT_H
#define REBOOT_H

#include <stdbool.h>

/* Restart, into BOOTSEL when asked. Stops core 1 and takes the PSRAM out
 * of QPI mode first, as frank-ecat's platform_reboot() does: a warm reset
 * leaves a QPI PSRAM talking on the QSPI bus, and the boot ROM then
 * cannot read the flash and the chip sits in the ROM until a power
 * cycle. */
void __attribute__((noreturn)) frank_reboot(bool bootsel);

#endif /* REBOOT_H */
