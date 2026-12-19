/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * dlgs.h — the two modal windows that are not test results.
 *
 * Audio and gamepads have the same shape as each other and a different
 * shape from everything else in this firmware: they run until the
 * operator says stop, and the verdict is something a person reaches
 * rather than something the firmware measures. Neither belongs in a list
 * of rows with a pass or a fail against it.
 *
 * They take the desktop painter as a callback rather than reaching for
 * main.c's state, so that ui/ stays unaware of tests and app/ keeps one
 * definition of what the screen behind a dialog looks like.
 */
#ifndef DLGS_H
#define DLGS_H

#include "detect.h"
#include "registry.h"
#include "frank_audio.h"

/* Dialog margins.
 *
 * UI_WIN_PAD alone is six pixels, which is right for a list window whose
 * rows carry their own inset and much too tight for a dialog: text
 * landed hard against the frame on all three, and the button sat on the
 * bottom edge. These sit *inside* the content rectangle, so every dialog
 * breathes the same amount and none of them can drift.
 *
 *   INSET  left and right
 *   TOP    above the first line
 *   FOOT   between the last line and the button row
 *   BOT    below the button
 */
#define DLG_INSET 12
#define DLG_TOP    8
#define DLG_FOOT  16
#define DLG_BOT    8

typedef struct {
    const detect_result_t *detect;

    /* Compose the desktop into the back buffer. Must NOT present: the
     * dialog draws on top and presents once, so the operator never sees
     * a frame with the background but not the window. */
    void (*paint_background)(void);
} dlg_ctx_t;

/* Loop the melody through left, right and centre until Esc or Stop. */
void dlg_audio(const dlg_ctx_t *c, audio_src_t src);

/* Every keyboard shortcut, on screen. F1, or the mark menu. */
void dlg_help(const dlg_ctx_t *c);

/* A keyboard on screen, lighting keys while they are held. Both the USB
 * and PS/2 keyboards feed it. */
void dlg_keys(const dlg_ctx_t *c);

/* The board's own key matrix, scanned directly - FRANK ZX's forty keys.
 * Lights what is held, remembers what has answered, and names the pins
 * of a row or column that has not. */
void dlg_matrix(const dlg_ctx_t *c);

/* Live button display for both controller ports, until Esc or Stop. */
void dlg_nespad(const dlg_ctx_t *c);

/* Watch the tape input and draw what arrives, until Esc or Stop. */
void dlg_tape(const dlg_ctx_t *c);

/* The PS/2 ports, watched live. A port with nothing plugged into it is
 * silent and so is a broken one, so this shows the traffic and lets the
 * operator judge. */
void dlg_ps2(const dlg_ctx_t *c);

/* The indicator LEDs. Firmware can drive a pin and cannot see light, so
 * this drives them and leaves the verdict to whoever is looking. */
void dlg_led(const dlg_ctx_t *c);

/* Send the board's WS2812 one "off" frame, if it has one. A WS2812B-2020
 * can come up lit, and nothing else writes to it until the LED test runs,
 * so FRANK Next rev B sat at full white from power-on. Called at boot. */
void led_ws2812_off(const detect_result_t *d);

/* The whole suite on repeat, counting failures per row. Catches the
 * class of fault a single cold pass never will. */
void dlg_burnin(const dlg_ctx_t *c, registry_results_t *r);

/* Tests > Slave: the second processor's rows, run when the dialog opens
 * and again on R. `r` is scratch, like burn-in's. */
void dlg_slave(const dlg_ctx_t *c, registry_results_t *r);

/* Clocks and voltage for the next boot, and only that one. Nothing is
 * stored: a clock the board cannot hold is undone by a power cycle. */
void dlg_overclock(const dlg_ctx_t *c);

/* Set the DS3231, on the boards that carry one.
 *
 * Opening on the time the part already holds makes an unchanged Enter
 * mean "clear the oscillator-stop flag and leave the time alone", which
 * is the smaller of the two things this was asked for. */
typedef enum {
    DLG_RTC_CANCELLED = 0,
    DLG_RTC_SET,
    DLG_RTC_FAILED,      /* the bus would not take the write */
    DLG_RTC_NO_CLOCK,    /* no RTC on this board, or it did not answer */
} dlg_rtc_result_t;

dlg_rtc_result_t dlg_rtc(const dlg_ctx_t *c);

/* The overclock campaign — see dlg_octune.c.
 *
 * Two entry points because it spans reboots. dlg_octune() is what the
 * menu opens: it explains the method, takes the one choice worth taking,
 * and starts the run. dlg_octune_resume() is what each boot of a running
 * campaign calls instead of the test suite. */
void dlg_octune(const dlg_ctx_t *c);

/* `applied` is whether this boot actually took a clock request. False on
 * a boot the campaign expected to be an attempt is the signature of a
 * candidate that hung and was reset by the watchdog — main() is the only
 * place that knows, so it says. */
void dlg_octune_resume(const dlg_ctx_t *c, bool applied);

#endif /* DLGS_H */
