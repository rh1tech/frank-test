/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * video_select.h — deciding which output to bring up.
 *
 * Precedence, highest first:
 *
 *   1. a key held during the boot window   H / V / C / A
 *   2. a mode the Video menu asked for before it rebooted
 *   3. the build: -DFRANK_VIDEO_OUT=hdmi|vga
 *   4. HDMI, or the board's only output if it has no HDMI
 *
 * Nothing is detected. See video_select.c for why, and release.sh for
 * the two images each package gets.
 */
#ifndef VIDEO_SELECT_H
#define VIDEO_SELECT_H

#include "board_desc.h"
#include "video_mode.h"

/* A place a keypress can come from. Returns the character, or -1 when
 * nothing is pending. Must not block.
 *
 * Registered rather than called directly because the sources differ per
 * board and per build: USB HID is only present in the HID configuration,
 * PS/2 only on the boards that have a connector, and neither should be a
 * link dependency of the core. */
typedef int (*video_key_source_fn)(void);

/* Say the UART pins are not a console on this board — on every board
 * with PS/2 they are the mouse. Call before the boot window. */
void video_select_no_console(void);

/* True when U was held during the boot window: the operator wants the
 * UART console more than the PS/2 mouse on a board where the two share
 * GP0/GP1. Only meaningful after video_select_boot_window(). */
bool video_select_console_kept(void);

void video_select_add_source(video_key_source_fn fn, const char *name);

typedef enum {
    VIDEO_CHOICE_BOOT_KEY = 0,
    VIDEO_CHOICE_STICKY,
    VIDEO_CHOICE_COMPILED,
    VIDEO_CHOICE_DEFAULT,
} video_choice_source_t;

typedef struct {
    frank_video_mode_t    mode;
    video_choice_source_t source;
    const char           *key_source_name;  /* which input answered */
} video_choice_t;

/* Run the boot window and decide.
 *
 * `window_ms` should be long enough for the slowest input a board has
 * that could realistically answer — USB HID enumeration is the limit at
 * roughly a second and a half. Sources that become ready late still
 * count, provided they answer before the window closes.
 *
 * A key pressed here lasts for this boot only. 'A' takes the build's
 * own output, which is also what happens when nothing is pressed.
 */
void video_select_boot_window(const frank_board_desc_t *board,
                              uint32_t window_ms,
                              video_choice_t *out);

/* Runtime change. Returns true if the caller should reboot to apply it.
 *
 * Switching inside one backend family is live; switching across families
 * is a persist-and-reboot, because HSTX HDMI, DispHSTX VGA and the
 * composite driver each claim core 1, DMA_IRQ_0 and the same eight pins,
 * and writing four correct teardown paths to save 200 ms of reboot is
 * poor value. See video_backend.h. */
bool video_select_set(frank_video_mode_t mode, bool persist);

const char *video_choice_source_name(video_choice_source_t s);

#endif /* VIDEO_SELECT_H */
