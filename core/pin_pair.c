/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * pin_pair.c — are two adjacent pins joined?
 *
 * testPins() from frank-msx drivers/test_pins.c (originally murmnes),
 * unchanged in behaviour. It used to live in video_detect.c, where it
 * looked for a passive HDMI-to-VGA ribbon shorting the clock pair; video
 * is no longer detected, and this stays for the adjacent-pin short scan.
 */

#include "pin_pair.h"

#include "hardware/gpio.h"
#include "pico/stdlib.h"
#include "pico/stdio.h"

/* Result encoding, preserved from the original so its log lines and the
 * murmulator-tester documentation still read the same way:
 *
 *   bit 5  the link was confirmed by an active drive test, not just by
 *          reading pulls
 *   bit 4  pin0 with internal pull-down
 *   bit 3  pin0 with internal pull-up
 *   bit 2  pin1 with internal pull-down
 *   bit 1  pin1 with internal pull-up
 *   bit 0  the two pins look connected
 */

/* Put a pad back the way it was found. SIO and NULL both mean "nobody
 * owned this", so leaving those alone is correct. */
static void restore_pad(unsigned pin, gpio_function_t f) {
    if (f != GPIO_FUNC_SIO && f != GPIO_FUNC_NULL)
        gpio_set_function(pin, f);
}

/* Drive pin0, watch pin1, once per polarity. */
static bool drive_and_watch(unsigned pin0, unsigned pin1, bool drive_high) {
    gpio_init(pin0);
    gpio_set_dir(pin0, GPIO_OUT);
    gpio_put(pin0, drive_high);

    gpio_init(pin1);
    gpio_set_dir(pin1, GPIO_IN);
    /* Pull the watched pin the opposite way, so only a real connection
     * can drag it across. */
    if (drive_high) gpio_pull_down(pin1); else gpio_pull_up(pin1);
    sleep_ms(33);

    const bool followed = drive_high ? gpio_get(pin1) : !gpio_get(pin1);

    gpio_deinit(pin0);
    gpio_deinit(pin1);
    return followed;
}

/* A pair is only connected if pin1 follows pin0 *both* ways.
 *
 * Testing one polarity was enough to produce a short that appeared on
 * the first run after reset and never again: a floating pin holds charge
 * from whatever last drove it, and against a pull-down it can read high
 * once and settle by the time the operator runs the tests a second time.
 * Nothing physical behaves that way. A soldered-together pair follows
 * high when driven high and low when driven low, every time, so both are
 * now required and the transient cannot pass.
 *
 * The value was also written after the settle rather than before it, so
 * the pad spent the wait driving low and the level was sampled almost
 * immediately after it changed. */
static int test_drive_case(unsigned pin0, unsigned pin1, int res,
                           bool drive_high) {
    if (!drive_and_watch(pin0, pin1, true))  return res;
    if (!drive_and_watch(pin0, pin1, false)) return res;

    res |= drive_high ? ((1 << 5) | 1) : 1;
    return res;
}

int pin_pair_test(unsigned pin0, unsigned pin1) {
    int res = 0;

    /* Save both pads' functions and put them back on the way out.
     *
     * gpio_init() routes a pad to SIO and gpio_deinit() leaves it
     * unassigned, so probing GP0 or GP1 disconnects the console UART for
     * good. Video detection only ever touched GP12/13 and never noticed;
     * the adjacent-pin short scan walks every pin on the chip and killed
     * the console on its first run, silently, right after the row above
     * it had printed. */
    const gpio_function_t f0 = gpio_get_function(pin0);
    const gpio_function_t f1 = gpio_get_function(pin1);

#ifdef PICO_DEFAULT_LED_PIN
    if (pin0 == PICO_DEFAULT_LED_PIN || pin1 == PICO_DEFAULT_LED_PIN) return res;
#endif

    /* Anything queued should leave before the pads are disturbed. */
    stdio_flush();

    /* Passive pass: both pins with pull-down, then both with pull-up. */
    gpio_init(pin0); gpio_set_dir(pin0, GPIO_IN); gpio_pull_down(pin0);
    gpio_init(pin1); gpio_set_dir(pin1, GPIO_IN); gpio_pull_down(pin1);
    sleep_ms(33);
    int p0_pd = gpio_get(pin0), p1_pd = gpio_get(pin1);
    gpio_deinit(pin0); gpio_deinit(pin1);

    gpio_init(pin0); gpio_set_dir(pin0, GPIO_IN); gpio_pull_up(pin0);
    gpio_init(pin1); gpio_set_dir(pin1, GPIO_IN); gpio_pull_up(pin1);
    sleep_ms(33);
    int p0_pu = gpio_get(pin0), p1_pu = gpio_get(pin1);
    gpio_deinit(pin0); gpio_deinit(pin1);

    res = (p0_pd << 4) | (p0_pu << 3) | (p1_pd << 2) | (p1_pu << 1);

    /* A connection is only possible when both pins present the same
     * passive picture. When they do, confirm it by driving one and
     * watching the other; when they do not, the passive reading already
     * rules it out and nothing is driven. */
    if (p0_pd == p1_pd && p0_pu == p1_pu) {
        if (p0_pd == 1 && p0_pu == 1)       res = test_drive_case(pin0, pin1, res, false);
        else if (p0_pd == 0 && p0_pu == 1)  res = test_drive_case(pin0, pin1, res, true);
        else if (p0_pd == 0 && p0_pu == 0)  res = test_drive_case(pin0, pin1, res, true);
    } else if (p0_pd == 1 && p0_pu == 0 && p1_pd == 1 && p1_pu == 0) {
        /* Contradictory on both pins in the same way — the original
         * treats this as connected without a further test. */
        res |= (1 << 5) | 1;
    }

    restore_pad(pin0, f0);
    restore_pad(pin1, f1);
    return res;
}
