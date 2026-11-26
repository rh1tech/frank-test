/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "reboot.h"

#include <stdio.h>

#include "hardware/structs/psm.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "psram_init.h"

void __attribute__((noreturn)) frank_reboot(bool bootsel) {
    stdio_flush();
    sleep_ms(20);

    if (get_core_num() == 0) {
        /* Stop core 1, which runs the scanout and may be reading PSRAM.
         * Not multicore_reset_core1(): that waits for core 1's boot ROM
         * to answer on the FIFO, and frank-ecat saw it hang there. */
        hw_set_bits(&psm_hw->frce_off, PSM_FRCE_OFF_PROC1_BITS);
        while (!(psm_hw->frce_off & PSM_FRCE_OFF_PROC1_BITS)) tight_loop_contents();
        busy_wait_us(10);
        /* Released again: it restarts into the boot ROM, which waits for
         * a launch and does not touch PSRAM. Left forced off, the bit
         * survives the watchdog reboot and the chip does not come back. */
        hw_clear_bits(&psm_hw->frce_off, PSM_FRCE_OFF_PROC1_BITS);
        busy_wait_us(10);
    }

    save_and_disable_interrupts();
    psram_reset_to_spi();
    if (bootsel) reset_usb_boot(0, 0);
    watchdog_reboot(0, 0, 10);
    while (1) tight_loop_contents();
}
