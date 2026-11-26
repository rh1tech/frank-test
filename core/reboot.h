/*
 * FRANK universal test firmware — reboot
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * frank_reboot() is frank-sdk's now (frank-sdk/platform/recovery.c): core 1
 * forced off, interrupts off, the PSRAM back to SPI mode, the boot clock,
 * flash timing and voltage (with the regulator's ceiling) restored, then
 * BOOTSEL or a watchdog reboot. What this file used to do, and the clock
 * part on top: a warm reboot no longer starts the boot ROM at an overclock's
 * flash timing.
 */
#ifndef REBOOT_H
#define REBOOT_H

#include "frank/platform.h"

#endif /* REBOOT_H */
