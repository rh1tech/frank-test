/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * ui_video_cvbs.c — composite from one pin.
 *
 * frank-sdk's drivers/video/cvbs: NTSC, 240p, a 320x240 picture from an
 * 8-bit palette, made by one PWM slice whose compare register DMA rewrites
 * at four samples per subcarrier cycle. It needs clk_sys at exactly
 * 315 MHz, which is why an image with this output boots there
 * (FRANK_VIDEO_OUT=cvbs sets FRANK_BOOT_MHZ to 315).
 *
 * It serves the boards whose composite is a single pin (FRANK PGA rev B's
 * GPIO30, frank_pins_t.cvbs) and refuses the rest; the 8-pin encoder in
 * ui_video_tv.c refuses these, so neither drives the other's pins.
 *
 * What it shows is what the 8-pin backend shows - the text page, 42
 * columns of the same results, because 6-pixel type does not survive a
 * composite line - drawn into the frame the driver reads a row at a time.
 */

#include "ui_textpage.h"
#include "ui_video.h"
#include "ui_palette.h"

#include "cvbs.h"

#include "frank/platform.h"   /* frank_launch_core1: its stack in main RAM */
#include "pico/multicore.h"
#include "pico/stdlib.h"

#include <string.h>

static uint8_t *cv_frame;            /* CVBS_W x CVBS_H, one byte a pixel */
static volatile bool cv_running;

static const uint8_t *__not_in_flash_func(cv_row)(uint32_t y) {
    return cv_frame + (size_t)y * CVBS_W;
}

/* The line interrupt belongs to the core that starts the driver, so it
 * starts on core 1 and leaves core 0 to the interface. */
static void cv_core1_run(void) {
    for (unsigned i = 0; i < UI_PALETTE_LEN; i++) {
        const uint32_t c = ui_palette_rgb888[i];
        cvbs_set_palette((uint8_t)i, (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c);
    }
    cvbs_set_row_source(cv_row);
    cvbs_start();
    cv_running = true;
    while (true) tight_loop_contents();
}

static bool cv_init(void) {
    const int pin = ui_video_cvbs_pin();
    if (pin < 0) return false;
    if (!cvbs_init((unsigned)pin)) return false;   /* clk_sys is not 315 MHz */

    ui_video_surface();
    cv_frame = ui_video_spare_bits();
    memset(cv_frame, 0, CVBS_W * CVBS_H);
    ui_textpage_target(cv_frame, CVBS_W, CVBS_H);

    /* reset before launch: a watchdog reboot leaves core 1 running the
     * previous scanout (see ui_video_tv.c) */
    multicore_reset_core1();
    frank_launch_core1(cv_core1_run);
    return true;
}

static void cv_present(void) {
    if (ui_textpage_ready()) ui_textpage_draw();
}

static uint32_t cv_frames(void) { return cvbs_fields; }

const ui_video_backend_t ui_video_backend_cvbs = {
    .name     = "Composite 320x240 (one pin)",
    .mode     = VIDEO_COMPOSITE,
    .init     = cv_init,
    .shutdown = NULL,      /* a core, a PWM slice and two DMA channels: reboot */
    .present  = cv_present,
    .frames   = cv_frames,
};
