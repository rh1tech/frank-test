/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "registry.h"

#include <stdio.h>
#include <string.h>

/* The suites, gathered here rather than each registering itself at
 * startup. A static list is inspectable in a diff and orders itself the
 * way it will appear on screen, which a constructor-based registry does
 * not. */
extern const frank_test_t frank_tests_memory[];
extern const unsigned     frank_tests_memory_len;
extern const frank_test_t frank_tests_board[];
extern const unsigned     frank_tests_board_len;
extern const frank_test_t frank_tests_link[];
extern const unsigned     frank_tests_link_len;
extern const frank_test_t frank_tests_psram_spi[];
extern const unsigned     frank_tests_psram_spi_len;
extern const frank_test_t frank_tests_sd[];
extern const unsigned     frank_tests_sd_len;
extern const frank_test_t frank_tests_esp[];
extern const unsigned     frank_tests_esp_len;
extern const frank_test_t frank_tests_usb[];
extern const unsigned     frank_tests_usb_len;

/* Flattened once at first use: the main suites in one list, the slave's
 * in another. */
static frank_test_t main_tests[40], slave_tests[16];
static unsigned     main_len, slave_len;

static void add(frank_test_t *dst, unsigned *len, unsigned cap,
                const frank_test_t *src, unsigned n) {
    for (unsigned i = 0; i < n && *len < cap; i++) dst[(*len)++] = src[i];
}

static void gather(void) {
    if (main_len) return;

    add(main_tests, &main_len, 40, frank_tests_memory,    frank_tests_memory_len);
    add(main_tests, &main_len, 40, frank_tests_board,     frank_tests_board_len);
    add(main_tests, &main_len, 40, frank_tests_psram_spi, frank_tests_psram_spi_len);
    add(main_tests, &main_len, 40, frank_tests_sd,        frank_tests_sd_len);
    add(main_tests, &main_len, 40, frank_tests_esp,       frank_tests_esp_len);
    add(main_tests, &main_len, 40, frank_tests_usb,       frank_tests_usb_len);
    add(slave_tests, &slave_len, 16, frank_tests_link,    frank_tests_link_len);
}

const frank_test_t frank_tests[] = { { 0 } };   /* unused; see gather() */
const unsigned     frank_tests_len = 0;

void registry_prepare(registry_results_t *r, const detect_result_t *d,
                      registry_group_t group) {
    gather();
    memset(r, 0, sizeof(*r));

    /* The union of what the board claims and what the probes proved.
     *
     * Without the second half, a board that detection could not name
     * falls back to the fleet-wide minimum (board_table.c) and then
     * reports its 8 MB of PSRAM as "not fitted" — with the size and chip
     * select printed two lines above in the detection log. */
    const frank_caps_t caps = (d->board ? d->board->caps : 0)
                            | registry_detected_caps(d);

    /* An unidentified board runs nothing.
     *
     * The fallback descriptor only asserts the pin conventions the whole
     * fleet shares, so tests gated on anything else would report "not
     * fitted" about hardware nobody has looked for — and the ones that
     * *did* run would be measuring pins whose function is a guess. A
     * screen full of confident results derived from an unknown pin map is
     * worse than an empty one. */
    const bool identified = d->board && d->board->id != FRANK_BOARD_UNKNOWN;

    /* The two lists, in order: main first, so REG_ALL reads as the main
     * screen with the slave's rows after it. */
    const struct { const frank_test_t *t; unsigned n; } src[2] = {
        { group == REG_SLAVE ? NULL : main_tests, group == REG_SLAVE ? 0 : main_len },
        { group == REG_MAIN  ? NULL : slave_tests, group == REG_MAIN ? 0 : slave_len },
    };

    unsigned n = 0;
    for (unsigned s = 0; s < 2; s++) {
        for (unsigned j = 0; j < src[s].n && n < 40; j++) {
            const frank_test_t *t = &src[s].t[j];

            /* The gate. A board that lacks the hardware gets no row at
             * all - before anything runs, so the list is complete and
             * honest from the first frame. That is a claim about the
             * hardware and can only be made when the board is known: on
             * the fallback descriptor the capability mask is the
             * fleet-wide minimum, so a missing bit means "we never found
             * out", and the row stays. Getting that wrong once told the
             * operator a Core 2 had no inter-processor link. */
            const bool lacks_all = t->requires &&
                                   (caps & t->requires) != t->requires;
            const bool lacks_any = t->requires_any &&
                                   (caps & t->requires_any) == 0;
            if (identified && (lacks_all || lacks_any)) continue;

            r->test[n]        = t;
            r->detail[n][0]   = '\0';
            r->rows[n].icon   = t->icon;
            r->rows[n].name   = t->name;
            r->rows[n].detail = r->detail[n];

            if (!identified) {
                r->rows[n].state = TEST_NORUN;
                snprintf(r->detail[n], TEST_DETAIL_LEN, "select a board first");
            } else {
                r->rows[n].state = TEST_PENDING;
            }
            n++;
        }
    }
    r->count = n;
    registry_tally(r);
}

void registry_run_one(registry_results_t *r, unsigned i,
                      const detect_result_t *d, test_progress_fn progress) {
    gather();
    if (i >= r->count) return;

    const frank_test_t *t = r->test[i];
    if (!t || r->rows[i].state == TEST_NA) return;

    r->rows[i].state    = TEST_RUNNING;
    r->rows[i].progress = 0;

    r->rows[i].state = t->run(d, r->detail[i], TEST_DETAIL_LEN, progress);
    registry_tally(r);
}

frank_caps_t registry_detected_caps(const detect_result_t *d) {
    frank_caps_t c = 0;

    if (d->psram_cs_found != PIN_NC && d->psram_bytes) c |= CAP_PSRAM_QMI;
    if (d->i2c_ds3231)    c |= CAP_RTC_DS3231 | CAP_I2C;
    if (d->i2c_rv3032)    c |= CAP_RTC_RV3032 | CAP_I2C;
    if (d->i2c_tlv320)    c |= CAP_AUDIO_CODEC_I2C | CAP_I2C;
    if (d->i2c_es8311)    c |= CAP_AUDIO_ES8311 | CAP_I2C;
    if (d->onewire_found) c |= CAP_ONEWIRE_DS2401;
    /* A link peer only counts on a board that has link pins.
     *
     * Evidence outranks the table, but not to the point of inventing
     * hardware. On FRANK the link probe drives GP20-29, which there are
     * the gamepad ports and the ESP-01S UART, and something answered —
     * so a single-processor board grew an inter-processor link and ran
     * two tests against it. */
    if (d->link_peer && d->board && d->board->pins.link_a_data != PIN_NC)
        c |= CAP_LINK;

    /* Video is not inferred here. A backend that came up proves the
     * firmware configured one, not that anything is plugged in — and
     * ui_video_current() is the honest place to ask that. */
    return c;
}

void registry_tally(registry_results_t *r) {
    r->passed = r->failed = r->na = r->norun = r->pending = 0;
    for (unsigned i = 0; i < r->count; i++) {
        switch (r->rows[i].state) {
            case TEST_PASS:  r->passed++;  break;
            case TEST_FAIL:  r->failed++;  break;
            case TEST_NA:    r->na++;      break;
            case TEST_NORUN: r->norun++;   break;
            default:         r->pending++; break;
        }
    }
}
