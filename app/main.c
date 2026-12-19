/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * main.c — the application.
 *
 * Boot order is not arbitrary:
 *
 *   1. clocks and vreg        — the HSTX path needs a clock it can
 *                               divide to 126 MHz; see ui_video_hstx.c
 *   2. console                — so a failure after this point is visible
 *   3. detection              — must run before anything claims the pins
 *                               it probes, and before core 1 starts:
 *                               the flash identify step drops the QMI out
 *                               of XIP and would hang a core fetching
 *                               from flash
 *   4. video                  — launches core 1 for scanout
 *   5. tests, redrawing between each
 */

#include "detect.h"
#include "i2c_bb.h"
#include "dlgs.h"
#include "report.h"
#include "oc_campaign.h"
#include "oc_request.h"
#include "rtc_ds3231.h"
#include "psram_init.h"
#include "reboot.h"
#include "frank_audio.h"
#include "mem_test.h"
#include "pcm5122.h"
#include "pinsig.h"
#include "registry.h"

void tests_link_init(const detect_result_t *d);
bool tests_link_poll(void);
#include "settings.h"
#include "ui_desktop.h"
#include "ui_input.h"
#include "ui_video.h"
#include "video_select.h"

#include "hardware/clocks.h"
#include "hardware/structs/timer.h"
#include "hardware/vreg.h"
#include "hardware/structs/powman.h"
#include "hardware/watchdog.h"
#include "pico/bootrom.h"
#include "hardware/structs/qmi.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "0.2"
#endif

static detect_result_t    g_detect;
static video_choice_t     g_choice;

/* The stored "keep the serial console" preference, read once at start-up
 * and toggled from File > Serial Console. Only meaningful on boards
 * where the PS/2 mouse and the console UART share GP0/GP1. */
static bool               g_console_kept;
static registry_results_t g_results;
static registry_results_t g_slave_results;     /* Tests > Slave */
static ui_menubar_t       g_menubar;
static ui_desktop_t       g_desk;

static char g_mcu_line[32];
static char g_serial[24];

/* Armed only for a boot the overclock campaign asked for, and disabled
 * the moment that campaign ends. A diagnostic firmware that reboots
 * itself in the middle of a burn-in would be a worse fault than the hang
 * it was guarding against, so this is never on during an ordinary
 * session. See dlg_octune.c. */
static bool g_watchdog_armed;

/* Progress marker. This is a diagnostic firmware, so "it stopped and
 * told you nothing" is the one failure mode it must not have.
 *
 * It is also where the campaign's watchdog is fed. Every long step of
 * the boot is bracketed by one of these, so a candidate clock that takes
 * the core down between two of them stops the pets and gets reset — and
 * the last line printed says which step it died in, which is the other
 * half of what makes an unattended run worth anything. */
static void stage(const char *what) {
    if (g_watchdog_armed) watchdog_update();
    printf("[boot] %s\n", what);
    stdio_flush();
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

/* The row a test is currently narrating into. */
static unsigned g_running_row;

static void test_progress(int permille, const char *status);

static bool g_dirty = true;
static bool g_menu_only = false;

extern volatile uint32_t ui_hstx_vsync_count;
extern volatile uint32_t ui_hstx_swap_timeouts;
static uint32_t g_full_redraws, g_menu_redraws;

static void redraw(void);

static void redraw(void);

/* Repaint only the rectangle a menu occupies.
 *
 * There is no back buffer — the scanline renderer reads the framebuffer
 * in place — so a full recomposition rewrites pixels the beam is
 * displaying, and arrowing through a menu makes the entire screen
 * shimmer. The union of where the menu was and where it now is covers
 * everything that can have changed. */
static int g_last_menu_x, g_last_menu_y, g_last_menu_w, g_last_menu_h;

static void redraw_menu_area(void) {
    /* Composite draws its own screen and knows nothing of the menu's
     * rectangle, so a partial repaint would leave it showing the report
     * with the menu invisible. Send it the full path instead. */
    if (!ui_video_scans_front_buffer()) { redraw(); return; }

    g_menu_redraws++;
    int nx, ny, nw, nh;
    bool open = ui_menubar_dropdown_rect(&g_menubar, &nx, &ny, &nw, &nh);

    /* Union with the previous rectangle so a menu that just closed, or
     * one that grew, leaves nothing behind. */
    int x0 = 0, y0 = 0, x1 = UI_SCREEN_W, y1 = UI_MENUBAR_H;
    if (open) {
        if (nx < x0) x0 = nx;
        if (ny < y0) y0 = ny;
        if (nx + nw > x1) x1 = nx + nw;
        if (ny + nh > y1) y1 = ny + nh;
    }
    if (g_last_menu_w) {
        if (g_last_menu_x < x0) x0 = g_last_menu_x;
        if (g_last_menu_y < y0) y0 = g_last_menu_y;
        if (g_last_menu_x + g_last_menu_w > x1) x1 = g_last_menu_x + g_last_menu_w;
        if (g_last_menu_y + g_last_menu_h > y1) y1 = g_last_menu_y + g_last_menu_h;
    }

    const ui_pointer_t *pt = ui_input_pointer_last();
    ui_desktop_draw_clipped(ui_video_surface(), &g_desk, &g_menubar,
                            pt->x, pt->y, pt->present,
                            x0, y0, x1 - x0, y1 - y0);
    ui_video_present();

    g_last_menu_x = open ? nx : 0;
    g_last_menu_y = open ? ny : 0;
    g_last_menu_w = open ? nw : 0;
    g_last_menu_h = open ? nh : 0;
    g_dirty = false;
}

static void redraw(void) {
    g_full_redraws++;
    g_desk.rows      = g_results.rows;
    g_desk.row_count = (int)g_results.count;
    g_desk.passed    = (int)g_results.passed;
    g_desk.failed    = (int)g_results.failed;
    g_desk.na        = (int)g_results.na;
    g_desk.remaining = (int)g_results.pending;

    const ui_pointer_t *pt = ui_input_pointer_last();
    ui_desktop_draw(ui_video_surface(), &g_desk, &g_menubar,
                    pt->x, pt->y, pt->present);
    ui_video_present();
    g_dirty = false;
}

/* Compose the desktop without publishing it.
 *
 * The modal dialogs draw on top of this and present once, so the
 * operator never sees a frame with the background repainted but the
 * dialog not yet drawn. redraw() cannot be used for that: it presents,
 * which is exactly the flash this avoids. */
static void paint_desktop(void) {
    g_desk.rows      = g_results.rows;
    g_desk.row_count = (int)g_results.count;
    g_desk.passed    = (int)g_results.passed;
    g_desk.failed    = (int)g_results.failed;
    g_desk.na        = (int)g_results.na;
    g_desk.remaining = (int)g_results.pending;

    /* Cursor suppressed: the dialog draws over this and would bury it.
     * Each dialog calls ui_desktop_draw_cursor() as its last act. */
    ui_desktop_draw(ui_video_surface(), &g_desk, &g_menubar, 0, 0, false);
}

/* Keep the running test visible. The list is longer than the window, and
 * a run that scrolls off the bottom looks stalled. */
/* The row a run is currently executing, kept on screen and whole. Same
 * reasoning as scroll_to_selection(): the running row is the one being
 * read, and half of it is not worth having. */
static void follow(unsigned i) {
    g_desk.selected      = (int)i;
    g_desk.first_visible = ui_desktop_first_showing(&g_desk, (int)i);
}

/* ------------------------------------------------------------------ */
/* The wall clock                                                      */
/* ------------------------------------------------------------------ */

/* Hours and minutes at the right end of the menu bar, on the two boards
 * that carry a DS3231, and nothing at all on the rest.
 *
 * No seconds, and that is not laziness. There is no back buffer — the
 * scanline renderer reads the framebuffer in place — so every change to
 * the bar recomposes pixels the beam is displaying. Once a minute is
 * invisible; once a second would be a ticking shimmer across the top of
 * a screen someone is trying to read a test result on.
 *
 * The string is static and the interface holds a pointer to it, which is
 * what keeps ui/ from needing to know an RTC exists.
 */
static char g_clock_text[8];

static void clock_refresh(void) {
    if (!rtc_present(&g_detect)) {
        g_clock_text[0] = '\0';
        ui_menubar_set_right(NULL);
        return;
    }

    rtc_time_t t;
    if (!rtc_read(&g_detect, &t, NULL)) {
        /* The part answered during detection and does not now. Blank
         * rather than frozen: a clock stuck at the last good reading is
         * a lie that looks exactly like a working one. */
        if (g_clock_text[0]) { g_clock_text[0] = '\0'; g_dirty = true; }
        ui_menubar_set_right(NULL);
        return;
    }

    char next[sizeof(g_clock_text)];
    snprintf(next, sizeof(next), "%02u:%02u", (unsigned)t.hour, (unsigned)t.min);

    if (strcmp(next, g_clock_text) != 0) {
        snprintf(g_clock_text, sizeof(g_clock_text), "%s", next);
        /* A full redraw, not the menu-only path: something else may have
         * dirtied the screen in the same pass, and once a minute the
         * saving is not worth the risk of skipping it. */
        g_dirty = true;
    }
    ui_menubar_set_right(g_clock_text);
}

/* ~C rtc~ from the bench: the time, the lost flag and (RV-3032) the PMU
 * byte that decides whether the battery takes over at all; `set` as the
 * dialog does it; `reg R [V]` one raw register. */
static void cmd_rtc(const char *a) {
    if (!rtc_present(&g_detect)) {
        printf("rtc: none on this board\n");
        return;
    }
    unsigned y, mo, d, h, mi, s, reg, val;
    if (!strncmp(a, "set ", 4)) {
        if (sscanf(a + 4, "%u-%u-%u %u:%u:%u", &y, &mo, &d, &h, &mi, &s) != 6) {
            printf("rtc set YYYY-MM-DD hh:mm:ss\n");
            return;
        }
        const rtc_time_t t = { (uint16_t)y, (uint8_t)mo, (uint8_t)d, (uint8_t)h, (uint8_t)mi, (uint8_t)s };
        printf("rtc set: %s\n", rtc_set(&g_detect, &t) ? "ok" : "FAILED");
        g_dirty = true;
    } else if (!strcmp(a, "backup")) {
        bool on = false;
        const bool ok = rtc_backup(&g_detect, true, &on);
        printf("rtc backup: %s, switchover now %s\n", ok ? "written to the chip's EEPROM" : "FAILED",
               on ? "on" : "off");
    } else if (!strncmp(a, "reg ", 4)) {
        const int n = sscanf(a + 4, "%x %x", &reg, &val);
        if (n < 1) {
            printf("rtc reg R [V] (hex)\n");
            return;
        }
        uint8_t v = (uint8_t)val;
        const bool ok = rtc_reg(&g_detect, (uint8_t)reg, &v, n == 2);
        printf("rtc reg %02X %s %02X%s\n", reg, n == 2 ? "<-" : "=", v, ok ? "" : " (FAILED)");
        return;
    }
    rtc_time_t t;
    bool lost = false;
    if (!rtc_read(&g_detect, &t, &lost)) {
        printf("rtc: %s does not answer\n", rtc_chip_name(&g_detect));
        return;
    }
    printf("rtc: %s %04u-%02u-%02u %02u:%02u:%02u%s\n", rtc_chip_name(&g_detect), t.year, t.mon,
           t.day, t.hour, t.min, t.sec, lost ? "  LOST (the time cannot be trusted)" : "");
    uint8_t pmu;
    if (g_detect.i2c_rv3032 && rtc_reg(&g_detect, 0xC0u, &pmu, false)) {
        static const char *const bsm[4] = { "off", "direct", "level", "off" };
        printf("rtc: PMU %02X: backup switchover %s, trickle charge %s\n", pmu,
               bsm[(pmu >> 4) & 3u], (pmu & 3u) ? "on" : "off");
    }
}

#if UI_INPUT_USB_HID
extern void usbhid_report(void);
static void cmd_usb(const char *a) {
    (void)a;
    usbhid_report();
}
#endif

/* PS/2 left off by the image (the PiZero's: PIO-USB takes pio1, the PS/2
 * driver's PIO) */
#ifndef FRANK_NO_PS2
#define FRANK_NO_PS2 0
#endif

/* ~C detect~: the boot's detection report again, for a console that
 * attaches after it was printed */
static void cmd_detect(const char *a) {
    (void)a;
    detect_report(&g_detect);
}

extern void sd_probe(unsigned cs, unsigned clk, unsigned mosi, unsigned miso);

/* ~C sdprobe CS CLK MOSI MISO~: tests_sd.c's card bring-up on any pins */
static void cmd_sdprobe(const char *a) {
    unsigned cs, clk, mosi, miso;
    if (sscanf(a, "%u %u %u %u", &cs, &clk, &mosi, &miso) != 4) {
        printf("sdprobe CS CLK MOSI MISO\n");
        return;
    }
    sd_probe(cs, clk, mosi, miso);
}

/* ------------------------------------------------------------------ */
/* Board identity                                                      */
/* ------------------------------------------------------------------ */

/* Chosen by the operator this session. RAM only, deliberately.
 *
 * It used to be written to flash so the question would be asked once per
 * board rather than once per boot. That is the wrong trade for a bench
 * rig: a stored answer is invisible, survives the operator changing
 * their mind, and follows the *firmware* rather than the board when an
 * image is moved. A reset should start from what the hardware says. */
static const frank_board_desc_t *g_manual_board;

/* Enable exactly the menu items this board can honour.
 *
 * Called after detection and again whenever the operator overrides the
 * board, because both change the answer. An item that is enabled on
 * hardware it cannot reach is the worst of the three states: it invites
 * a keystroke and then either does nothing or drives pins that belong to
 * something else. */
static void gate_menus(void) {
    static const struct { audio_src_t src; int cmd; } audio_cmds[] = {
        { AUDIO_SRC_PWM, CMD_AUDIO_PWM },
        { AUDIO_SRC_I2S, CMD_AUDIO_I2S },
        { AUDIO_SRC_TS,  CMD_AUDIO_TS  },
        { AUDIO_SRC_PCM5122, CMD_AUDIO_PCM5122 },
        { AUDIO_SRC_TLV320_HP,  CMD_AUDIO_TLV320_HP  },
        { AUDIO_SRC_TLV320_SPK, CMD_AUDIO_TLV320_SPK },
        { AUDIO_SRC_ES8311,     CMD_AUDIO_ES8311     },
        { AUDIO_SRC_I2S_TDA1545A, CMD_AUDIO_I2S_TDA1545A },
    };
    for (unsigned i = 0; i < count_of(audio_cmds); i++)
        ui_desktop_set_cmd_enabled(audio_cmds[i].cmd,
                                   audio_src_available(&g_detect, audio_cmds[i].src));

    const bool nes = g_detect.board &&
                     g_detect.board->id != FRANK_BOARD_UNKNOWN &&
                     (g_detect.board->caps & CAP_GAMEPAD_NES) &&
                     g_detect.board->pins.pad_clk   != PIN_NC &&
                     g_detect.board->pins.pad_latch != PIN_NC &&
                     g_detect.board->pins.pad_d1    != PIN_NC;
    ui_desktop_set_cmd_enabled(CMD_NESPAD, nes);

    /* The dialog is worth opening whenever the board has a port, even
     * with nothing plugged in: "no bytes" against a port that exists is
     * a result, and the panel says what to check. */
    const bool ps2 = !FRANK_NO_PS2 && g_detect.board &&
                     g_detect.board->id != FRANK_BOARD_UNKNOWN &&
                     (g_detect.board->caps & CAP_PS2) &&
                     (g_detect.board->pins.ps2_kb_clk != PIN_NC ||
                      g_detect.board->pins.ps2_ms_clk != PIN_NC);
    ui_desktop_set_cmd_enabled(CMD_PS2, ps2);

    /* The board's own matrix, where it has one. Enabled with nothing
     * pressed for the same reason as PS/2: the keys exist whether or not
     * anyone has touched them yet. */
    const bool matrix = g_detect.board &&
                        g_detect.board->id != FRANK_BOARD_UNKNOWN &&
                        (g_detect.board->caps & CAP_KBD_MATRIX) &&
                        g_detect.board->pins.kbd_col_base != PIN_NC &&
                        g_detect.board->pins.kbd_row_base != PIN_NC;
    ui_desktop_set_cmd_enabled(CMD_MATRIX, matrix);

    const bool leds = g_detect.board &&
                      g_detect.board->id != FRANK_BOARD_UNKNOWN &&
                      (((g_detect.board->caps & CAP_LED_PLAIN) &&
                        g_detect.board->pins.led_plain != PIN_NC) ||
                       ((g_detect.board->caps & CAP_LED_WS2812) &&
                        g_detect.board->pins.led_ws2812 != PIN_NC));
    ui_desktop_set_cmd_enabled(CMD_LED, leds);

    ui_desktop_set_cmd_enabled(CMD_SLAVE, g_detect.board &&
                               g_detect.board->id != FRANK_BOARD_UNKNOWN &&
                               (g_detect.board->caps & CAP_LINK));

    /* Both halves of the question. The board has to declare an RTC, and
     * the part has to have answered during detection — a board that
     * should have one and does not is a fault to report, not a clock to
     * offer to set. */
    ui_desktop_set_cmd_enabled(CMD_SET_TIME, rtc_present(&g_detect));

    /* A report needs somewhere to put it. */
    const bool sd = g_detect.board &&
                    (g_detect.board->caps & CAP_SD) &&
                    g_detect.board->pins.sd_cs != PIN_NC;
    ui_desktop_set_cmd_enabled(CMD_REPORT, sd);

    /* The tape input needs both the comparator and a pin to read it on.
     * A DIP-gated board still qualifies: the switch is the operator's to
     * close, and the dialog says which one. */
    const bool tape = g_detect.board &&
                      g_detect.board->id != FRANK_BOARD_UNKNOWN &&
                      (g_detect.board->caps & CAP_TAPE_IN) &&
                      g_detect.board->pins.tape_in != PIN_NC;
    ui_desktop_set_cmd_enabled(CMD_TAPE, tape);

    /* A video mode needs both: a connector on the board, and a backend
     * in this firmware that can drive it. Only the first was being
     * checked, so VGA and Composite sat enabled on boards that have the
     * sockets — and selecting them quietly fell back to HDMI, which
     * looks exactly like VGA being broken. */
    static const struct { frank_video_mode_t mode; uint64_t cap; int cmd; } vid[] = {
        { VIDEO_HDMI,      CAP_VIDEO_HDMI,      CMD_VIDEO_HDMI      },
        { VIDEO_VGA,       CAP_VIDEO_VGA,       CMD_VIDEO_VGA       },
        { VIDEO_COMPOSITE, CAP_VIDEO_COMPOSITE, CMD_VIDEO_COMPOSITE },
    };
    /* The mode already running is greyed out too. Selecting it is a
     * no-op that still reads as a command the firmware ignored, and on
     * the analogue outputs it is worse than nothing: the display drops
     * sync while the interface repaints for a change that never
     * happens. */
    const ui_video_backend_t *open_now = ui_video_current();
    for (unsigned i = 0; i < count_of(vid); i++) {
        const bool on_board = g_detect.board &&
                              (g_detect.board->caps & vid[i].cap);
        const bool running  = open_now && open_now->mode == vid[i].mode;
        ui_desktop_set_cmd_enabled(vid[i].cmd,
                                   on_board && !running &&
                                   ui_video_mode_implemented(vid[i].mode));
    }
}

/* ------------------------------------------------------------------ */
/* Selection and hit-testing                                           */
/* ------------------------------------------------------------------ */

/* The interface publishes what it drew.
 *
 * This used to be a copy of ui_desktop.c's constants with a fixed row
 * count beside them, on the reasoning that one place should get to be
 * wrong rather than two. The copy drifted - it believed twenty rows fit
 * where the draw fitted more, which is why the scroll bar never appeared
 * - and rows stopped being a fixed height once a long detail started
 * wrapping onto a second line. Asking is now the only thing that can be
 * right. */
static int hit_row(int x, int y) {
    return ui_desktop_hit_row(&g_desk, x, y);
}

/* Keep the selection on screen, and whole.
 *
 * Counting rows was close enough while they were all the same height and
 * became wrong once one of them could be clipped by the bottom edge:
 * "rows shown" includes the part-drawn one, so a selection sitting in it
 * looked visible and was in fact cut through the middle. The interface
 * knows which rows fit because it drew them, so it answers rather than
 * being second-guessed here. */
static void scroll_to_selection(void) {
    if (g_desk.selected < 0) return;
    g_desk.first_visible = ui_desktop_first_showing(&g_desk, g_desk.selected);
}

static void scroll_by(int rows) {
    g_desk.first_visible += rows;
    int max = (int)g_results.count - ui_desktop_rows_shown();
    if (max < 0) max = 0;
    if (g_desk.first_visible > max) g_desk.first_visible = max;
    if (g_desk.first_visible < 0)   g_desk.first_visible = 0;
}

static void move_selection(int delta) {
    if (!g_results.count) return;
    if (g_desk.selected < 0) g_desk.selected = 0;
    else                     g_desk.selected += delta;
    if (g_desk.selected < 0) g_desk.selected = 0;
    if (g_desk.selected >= (int)g_results.count)
        g_desk.selected = (int)g_results.count - 1;
    scroll_to_selection();
}

/* A modal box, dismissed by any key. On screen, because a menu command
 * whose only effect is a line on a serial port is indistinguishable from
 * one that does nothing — which is exactly how this was reported. */
static char g_dlg[4][40];

static void show_dialog(const char *title, int nlines) {
    g_desk.dialog_title = title;
    for (int i = 0; i < 4; i++)
        g_desk.dialog_body[i] = (i < nlines) ? g_dlg[i] : NULL;
    g_desk.dialog_buttons[0]   = "OK";
    g_desk.dialog_button_count = 1;
    g_desk.dialog_focus        = 0;
    redraw();

    absolute_time_t end = make_timeout_time_ms(20000);
    while (absolute_time_diff_us(get_absolute_time(), end) > 0) {
        ui_input_task();
        if (ui_input_getkey() != UI_KEY_NONE) break;
        const ui_pointer_t *p = ui_input_pointer();
        if (p->pressed) break;
        sleep_ms(5);
    }

    g_desk.dialog_title        = NULL;
    g_desk.dialog_button_count = 0;
    redraw();
}

static void show_about(void) {
    snprintf(g_dlg[0], sizeof(g_dlg[0]), "FRANK test firmware v%s",
             FIRMWARE_VERSION);
    snprintf(g_dlg[1], sizeof(g_dlg[1]), "%s", g_desk.board_name);
    snprintf(g_dlg[2], sizeof(g_dlg[2]), "%s", g_desk.mcu_name);
    snprintf(g_dlg[3], sizeof(g_dlg[3]), "unit %s", g_desk.unit_serial);
    show_dialog("About", 4);
}

static void show_board_info(void) {
    detect_report(&g_detect);
    snprintf(g_dlg[0], sizeof(g_dlg[0]), "%s", g_desk.board_name);
    snprintf(g_dlg[1], sizeof(g_dlg[1]), "flash %06X   psram %u MB",
             (unsigned)g_detect.flash_jedec,
             (unsigned)(g_detect.psram_bytes / (1024u * 1024u)));
    snprintf(g_dlg[2], sizeof(g_dlg[2]), "fingerprint %u/%u pins",
             g_detect.best_score, g_detect.best_of);
    snprintf(g_dlg[3], sizeof(g_dlg[3]), "full detail on the console");
    show_dialog("Board Info", 4);
}

/* Every board this silicon could be — not only the ones that tied.
 *
 * Restricting the list to the fingerprint's candidates would mean the
 * operator can only confirm what the firmware already suspects, and the
 * whole reason this exists is that they may know something the pins
 * cannot show. */
#define PICK_MAX 24
static const frank_board_desc_t *g_pick[PICK_MAX];
static const char *g_pick_names[PICK_MAX];
static char        g_pick_label[PICK_MAX][32];

static void set_board_dialog(void) {
    int n = 0;
    for (unsigned i = 0; i < frank_board_table_len && n < PICK_MAX; i++) {
        const frank_board_desc_t *b = &frank_board_table[i];

        /* Slaves are not something you choose.
         *
         * A Core 2 slave is the other half of a board, not a board, and
         * it runs the peer image rather than this one. Listing it invited
         * picking it on the master, which would gate every test on the
         * wrong pin map. */
        if (b->role == FRANK_ROLE_SLAVE) continue;

        /* Every board, including the ones whose silicon does not match.
         *
         * This used to skip anything whose MCU differed from what was
         * detected, which quietly hid FRANK, microFRANK, miniFRANK and
         * zeroFRANK whenever the chip was an RP2350B. That is the wrong
         * call twice over: the whole point of this dialog is that the
         * operator knows something the probes do not, and a detector
         * that got the package wrong is exactly when you need to
         * override it. A mismatch is annotated, not hidden. */
        const bool fits = (b->mcu == g_detect.mcu || b->mcu == FRANK_MCU_ANY);
        if (fits) {
            snprintf(g_pick_label[n], sizeof(g_pick_label[n]), "%s", b->name);
        } else {
            snprintf(g_pick_label[n], sizeof(g_pick_label[n]), "%s  (%s)",
                     b->name, frank_mcu_class_name(b->mcu));
        }

        g_pick[n]       = b;
        g_pick_names[n] = g_pick_label[n];
        n++;
    }
    if (!n) return;

    /* Start on what is showing now, so Return is a no-op rather than a
     * surprise. */
    int sel = 0;
    for (int i = 0; i < n; i++)
        if (g_detect.board && g_pick[i] == g_detect.board) sel = i;

    g_desk.picker_title = "Set Board";
    g_desk.picker_items = g_pick_names;
    g_desk.picker_count = n;
    g_desk.picker_sel   = sel;
    redraw();

    printf("[board] pick with arrows, Enter to accept, Esc to cancel\n");

    absolute_time_t end = make_timeout_time_ms(60000);
    while (absolute_time_diff_us(get_absolute_time(), end) > 0) {
        ui_input_task();
        int k = ui_input_getkey();
        if (k == UI_KEY_NONE) { sleep_ms(5); continue; }

        if (k == UI_KEY_UP)   { if (--g_desk.picker_sel < 0) g_desk.picker_sel = n - 1; redraw(); }
        else if (k == UI_KEY_DOWN) { if (++g_desk.picker_sel >= n) g_desk.picker_sel = 0; redraw(); }
        else if (k == UI_KEY_ESC) break;
        else if (k == UI_KEY_ENTER) {
            g_manual_board   = g_pick[g_desk.picker_sel];
            g_detect.board   = g_manual_board;
            g_detect.source  = DETECT_SRC_OPERATOR;
            g_desk.board_name  = g_manual_board->name;
            g_desk.manual_note = g_manual_board->manual_note;
            printf("[board] set to %s (this session only)\n",
                   g_manual_board->slug);
            /* The capability gate changes with the board, so the test
             * list has to be rebuilt — several rows will move between
             * n/a and pending. */
            /* The link stack may only now be known to exist. */
            tests_link_init(&g_detect);
            registry_prepare(&g_results, &g_detect, REG_MAIN);
            gate_menus();
            break;
        }
    }

    g_desk.picker_title = NULL;
    redraw();
}

/* The measured pin states against what the winning descriptor expected.
 * This is the evidence behind the verdict, and when the verdict is wrong
 * it is the first thing worth looking at. */
static void show_pin_signature(void) {
    snprintf(g_dlg[0], sizeof(g_dlg[0]), "%s", 
             g_detect.auto_guess ? g_detect.auto_guess->name : "no match");
    snprintf(g_dlg[1], sizeof(g_dlg[1]), "matched %u of %u pins",
             g_detect.best_score, g_detect.best_of);
    snprintf(g_dlg[2], sizeof(g_dlg[2]), "margin %d%%  %s",
             g_detect.margin / 10, g_detect.ambiguous ? "AMBIGUOUS" : "");

    if (g_detect.mismatch_count) {
        int off = snprintf(g_dlg[3], sizeof(g_dlg[3]), "disagreed:");
        for (unsigned i = 0; i < g_detect.mismatch_count && off < 34; i++)
            off += snprintf(g_dlg[3] + off, sizeof(g_dlg[3]) - off,
                            " GP%u", (unsigned)g_detect.mismatch[i]);
    } else {
        snprintf(g_dlg[3], sizeof(g_dlg[3]), "every pin agreed");
    }
    show_dialog("Pin Signature", 4);
}

/* Colour bars, so a monitor's own no-signal pattern cannot be mistaken
 * for ours. Held until a key. */
static void show_test_card(void) {
    ui_surface_t *s = ui_video_surface();
    static const uint8_t bars[8] = {
        UI_WHITE, UI_WARN, UI_OK, UI_OK_L, UI_ACCENT_L, UI_ACCENT,
        UI_FAIL, UI_BLACK
    };
    for (int i = 0; i < 8; i++)
        ui_fill(s, i * (UI_SCREEN_W / 8), 0, UI_SCREEN_W / 8, UI_SCREEN_H - 40,
                bars[i]);
    ui_fill(s, 0, UI_SCREEN_H - 40, UI_SCREEN_W, 40, UI_PAPER);
    ui_text_centred(s, 0, UI_SCREEN_H - 26, UI_SCREEN_W,
                    "640x480  -  press any key", UI_BLACK);
    ui_video_present();

    absolute_time_t end = make_timeout_time_ms(30000);
    while (absolute_time_diff_us(get_absolute_time(), end) > 0) {
        ui_input_task();
        if (ui_input_getkey() != UI_KEY_NONE) break;
        sleep_ms(5);
    }
    redraw();
}

static void print_help(void) {
    printf("\n  Alt+F/B/V/U/T  open a menu      arrows  navigate\n"
           "  Enter          activate / run   Esc     close\n"
           "  A run all   R restart   Y confirm screen   ? this\n");
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

static void run_all(void);

/* Which command does this bare key equate to? The menus already declare
 * their equivalents, so walk them rather than keeping a second list that
 * can disagree with what is drawn on screen. */
static int cmd_for_key(int k) {
    if (k < 0 || k > 0xFF) return CMD_NONE;
    char c = (char)k;
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');

    for (int m = 0; m < g_menubar.count; m++) {
        const ui_menu_t *mn = &g_menubar.menus[m];
        for (int i = 0; i < mn->count; i++) {
            const ui_menu_item_t *it = &mn->items[i];
            if (!it->label || !it->enabled || !it->key) continue;
            char ik = it->key;
            if (ik >= 'a' && ik <= 'z') ik = (char)(ik - 'a' + 'A');
            if (ik == c) return it->cmd;
        }
    }
    return CMD_NONE;
}

static void do_command(int cmd) {
    switch (cmd) {
        case CMD_RUN_ALL:      run_all(); break;
        case CMD_RUN_SELECTED:
            if (g_desk.selected >= 0) {
                g_running_row = (unsigned)g_desk.selected;
                registry_run_one(&g_results, g_running_row, &g_detect,
                                 test_progress);
            }
            break;

        case CMD_VIDEO_HDMI:      ui_video_switch(VIDEO_HDMI);      break;
        case CMD_VIDEO_VGA:       ui_video_switch(VIDEO_VGA);       break;
        case CMD_VIDEO_COMPOSITE: ui_video_switch(VIDEO_COMPOSITE); break;
        case CMD_VIDEO_AUTO:      ui_video_switch(VIDEO_AUTO);      break;

        /* Stored, not applied. The mouse claims GP0/GP1 once during
         * start-up and there is no safe way to hand them back to a UART
         * underneath a running PS/2 state machine, so this takes effect
         * on the next boot and the dialog says so. */
        case CMD_OVERCLOCK: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_overclock(&ctx);
            redraw();
            break;
        }

        case CMD_OCTUNE: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_octune(&ctx);
            redraw();
            break;
        }

        case CMD_SET_TIME: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            const dlg_rtc_result_t rr = dlg_rtc(&ctx);
            redraw();

            /* Silent on cancel. The other three all changed something,
             * or failed to, and both are worth a sentence. */
            if (rr == DLG_RTC_SET) {
                clock_refresh();
                snprintf(g_dlg[0], sizeof(g_dlg[0]), "The clock is set, and the");
                snprintf(g_dlg[1], sizeof(g_dlg[1]), "power-loss flag is clear.");
                snprintf(g_dlg[2], sizeof(g_dlg[2]), "The RTC test will pass on");
                snprintf(g_dlg[3], sizeof(g_dlg[3]), "the next run.");
                show_dialog("Date and Time", 4);
            } else if (rr == DLG_RTC_FAILED) {
                snprintf(g_dlg[0], sizeof(g_dlg[0]), "The RTC would not take the");
                snprintf(g_dlg[1], sizeof(g_dlg[1]), "write. Check the I2C bus -");
                snprintf(g_dlg[2], sizeof(g_dlg[2]), "Board Info lists what");
                snprintf(g_dlg[3], sizeof(g_dlg[3]), "answered on it.");
                show_dialog("Date and Time", 4);
            }
            break;
        }

        case CMD_REPORT: {
            char name[32];
            const report_result_t rr =
                report_write(&g_detect, &g_results, name, sizeof(name));

            switch (rr) {
                case REPORT_OK:
                    snprintf(g_dlg[0], sizeof(g_dlg[0]), "Written to %.12s", name);
                    snprintf(g_dlg[1], sizeof(g_dlg[1]), "on the SD card.");
                    snprintf(g_dlg[2], sizeof(g_dlg[2]), "Runs are appended, so a");
                    snprintf(g_dlg[3], sizeof(g_dlg[3]), "board tested twice shows both.");
                    break;
                case REPORT_NO_BOARD:
                    snprintf(g_dlg[0], sizeof(g_dlg[0]), "No board identified.");
                    snprintf(g_dlg[1], sizeof(g_dlg[1]), "Board > Set Board first.");
                    break;
                case REPORT_NO_CARD:
                    snprintf(g_dlg[0], sizeof(g_dlg[0]), "No card, or no SD socket");
                    snprintf(g_dlg[1], sizeof(g_dlg[1]), "on this board.");
                    break;
                case REPORT_NO_FS:
                    snprintf(g_dlg[0], sizeof(g_dlg[0]), "The card has no filesystem");
                    snprintf(g_dlg[1], sizeof(g_dlg[1]), "this can write to.");
                    snprintf(g_dlg[2], sizeof(g_dlg[2]), "FAT16 or FAT32; exFAT is");
                    snprintf(g_dlg[3], sizeof(g_dlg[3]), "not supported.");
                    break;
                default:
                    snprintf(g_dlg[0], sizeof(g_dlg[0]), "The card would not take");
                    snprintf(g_dlg[1], sizeof(g_dlg[1]), "the file.");
                    break;
            }
            show_dialog("Save Report", rr == REPORT_OK ? 4 : 4);
            break;
        }

        case CMD_CONSOLE: {
            const bool keep = !g_console_kept;
            if (settings_set_console(keep)) {
                g_console_kept = keep;
                ui_desktop_set_cmd_checked(CMD_CONSOLE, keep);
                if (keep) {
                    snprintf(g_dlg[0], sizeof(g_dlg[0]), "Kept from the next boot.");
                    snprintf(g_dlg[1], sizeof(g_dlg[1]), "The PS/2 mouse stays off:");
                    snprintf(g_dlg[2], sizeof(g_dlg[2]), "it shares GP0/GP1 with the");
                    snprintf(g_dlg[3], sizeof(g_dlg[3]), "console UART.");
                } else {
                    snprintf(g_dlg[0], sizeof(g_dlg[0]), "Off from the next boot.");
                    snprintf(g_dlg[1], sizeof(g_dlg[1]), "The PS/2 mouse takes");
                    snprintf(g_dlg[2], sizeof(g_dlg[2]), "GP0/GP1, and the console");
                    snprintf(g_dlg[3], sizeof(g_dlg[3]), "goes with them.");
                }
                show_dialog("Serial Console", 4);
            } else {
                snprintf(g_dlg[0], sizeof(g_dlg[0]), "Could not write the setting.");
                show_dialog("Serial Console", 1);
            }
            break;
        }

        case CMD_RESTART:
            frank_reboot(false);
            break;

        case CMD_BOOTSEL:
            printf("[sys] entering BOOTSEL\n");
            frank_reboot(true);
            break;

        case CMD_ABOUT:  show_about();   break;

        case CMD_BOARD_INFO:    show_board_info();   break;
        case CMD_SET_BOARD:     set_board_dialog();  break;
        case CMD_SHOW_SIG:      show_pin_signature(); break;
        case CMD_VIDEO_TESTCARD: show_test_card();   break;

        case CMD_HELP: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_help(&ctx);
            redraw();
            break;
        }

        case CMD_AUDIO_PWM: case CMD_AUDIO_I2S: case CMD_AUDIO_TS:
        case CMD_AUDIO_PCM5122:
        case CMD_AUDIO_TLV320_HP: case CMD_AUDIO_TLV320_SPK:
        case CMD_AUDIO_ES8311: case CMD_AUDIO_I2S_TDA1545A: {
            /* The one audio path whose hardware is optional. The board
             * declares that it can take the hat, not that one is fitted,
             * so the menu item is always live - and without this the
             * dialog opened and closed again immediately, which is
             * indistinguishable from a menu item that does nothing. */
            if (cmd == CMD_AUDIO_PCM5122) {
                const frank_pins_t *p = &g_detect.board->pins;
                if (p->i2c_sda == PIN_NC || p->i2c_scl == PIN_NC ||
                    !pcm5122_detect((unsigned)p->i2c_sda,
                                    (unsigned)p->i2c_scl)) {
                    snprintf(g_dlg[0], sizeof(g_dlg[0]),
                             "Nothing answered at 0x4C on the");
                    snprintf(g_dlg[1], sizeof(g_dlg[1]),
                             "I2C bus. Is the PCM5122 hat");
                    snprintf(g_dlg[2], sizeof(g_dlg[2]),
                             "fitted, and seated fully?");
                    show_dialog("PCM5122", 3);
                    break;
                }
            }
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_audio(&ctx, cmd == CMD_AUDIO_PWM ? AUDIO_SRC_PWM
                          : cmd == CMD_AUDIO_I2S ? AUDIO_SRC_I2S
                          : cmd == CMD_AUDIO_TS  ? AUDIO_SRC_TS
                          : cmd == CMD_AUDIO_TLV320_HP  ? AUDIO_SRC_TLV320_HP
                          : cmd == CMD_AUDIO_TLV320_SPK ? AUDIO_SRC_TLV320_SPK
                          : cmd == CMD_AUDIO_ES8311     ? AUDIO_SRC_ES8311
                          : cmd == CMD_AUDIO_I2S_TDA1545A ? AUDIO_SRC_I2S_TDA1545A
                                                 : AUDIO_SRC_PCM5122);
            redraw();
            break;
        }

        case CMD_KEYS: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_keys(&ctx);
            redraw();
            break;
        }

        case CMD_MATRIX: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_matrix(&ctx);
            redraw();
            break;
        }

        case CMD_NESPAD: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_nespad(&ctx);
            redraw();
            break;
        }

        case CMD_BURNIN: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_burnin(&ctx, &g_results);
            redraw();
            break;
        }

        case CMD_SLAVE: {
            /* A list of its own, so the main screen keeps its results. */
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_slave(&ctx, &g_slave_results);
            redraw();
            break;
        }

        case CMD_LED: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_led(&ctx);
            redraw();
            break;
        }

        case CMD_PS2: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_ps2(&ctx);
            redraw();
            break;
        }

        case CMD_TAPE: {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            dlg_tape(&ctx);
            redraw();
            break;
        }

        /* Everything else is disabled in the menus, so reaching here at
         * all means an item was enabled without being wired up. */
        default:
            if (cmd) printf("[ui] command %d has no handler\n", cmd);
            break;
    }
}

/* ------------------------------------------------------------------ */
/* Running                                                             */
/* ------------------------------------------------------------------ */

static void test_progress(int permille, const char *status) {
    if (g_running_row >= g_results.count) return;

    g_results.rows[g_running_row].progress = permille;

    if (status) {
        snprintf(g_results.detail[g_running_row], TEST_DETAIL_LEN,
                 "%s", status);
        /* A status line the operator never sees is not a status line, so
         * this redraws immediately rather than waiting for the test to
         * finish. Costs a frame; the tests that use it are the slow ones
         * where a frame is nothing. */
        redraw();
    }
}

/* Anything that arrived while a run was in progress is not typing.
 *
 * run_all() never polls the keyboard, so bytes landing during it sit in
 * the buffer until the loop reads them afterwards - and on a board whose
 * console UART is shared with a peripheral, those bytes came from the
 * peripheral rather than from a person. They then arrive as hotkeys all
 * at once, the moment the run ends: a stale ESP reply pressing 'R' is
 * how the board came to reboot itself thirty seconds into the link soak,
 * which is nowhere near where the bytes were actually produced.
 *
 * The tests that borrow the UART drain it themselves. This is the
 * backstop for every other way noise reaches the same buffer, and it
 * costs nothing on a board where the console is only ever a console. */
static void discard_console_input(void) {
    while (getchar_timeout_us(0) != PICO_ERROR_TIMEOUT) { }
}

static void run_all(void) {
    registry_prepare(&g_results, &g_detect, REG_MAIN);
    redraw();

    if (!g_detect.board || g_detect.board->id == FRANK_BOARD_UNKNOWN) {
        printf("\n[run] board not identified - nothing run.\n"
               "      Board > Set Board (Alt+B) to choose one.\n");
        stdio_flush();
        discard_console_input();
        return;
    }

    for (unsigned i = 0; i < g_results.count; i++) {
        if (g_results.rows[i].state == TEST_NA) continue;

        follow(i);
        g_results.rows[i].state = TEST_RUNNING;
        redraw();

        g_running_row = i;
        registry_run_one(&g_results, i, &g_detect, test_progress);
        redraw();

        printf("  %-16s %s\n", g_results.rows[i].name,
               g_results.detail[i][0] ? g_results.detail[i] : "-");
        stdio_flush();
    }

    /* Back to the top when the run finishes.
     *
     * The run scrolls as it goes, so it ends parked on the last test -
     * which on a full board is Slave reset, three screens down, and
     * almost never what anyone wants to look at. The interesting rows
     * are at the top and the summary reads from there, so a finished run
     * leaves the list where a fresh one starts.
     *
     * The selection follows rather than being cleared: "Run Selected"
     * needs something to act on, and an enabled menu item with nothing
     * selected was the question that put this line here in the first
     * place. */
    if (g_results.count) {
        g_desk.selected      = 0;
        g_desk.first_visible = 0;
    }
    redraw();

    printf("\n[run] %u passed, %u failed, %u n/a, %u could not run\n",
           g_results.passed, g_results.failed, g_results.na, g_results.norun);
    print_help();
    stdio_flush();
    discard_console_input();
}


int main(void) {
    /* Never let an attached debugger stop the clock.
     *
     * TIMER0 pauses by default whenever a core is halted, and every
     * sleep_ms() in the SDK waits on it. With a probe attached — which
     * on this rig is always — a single halt for an `mdw` leaves the
     * timebase stopped, and the next sleep_ms() never returns. The
     * board then looks comprehensively dead: no banner, no USB
     * enumeration, no video, core 0 spinning in the alarm pool. It cost
     * an afternoon to recognise, because every symptom pointed at the
     * feature being worked on rather than at the debugger.
     *
     * A diagnostic firmware is debugged more than most, so it opts out
     * permanently. First statement in main(), before anything sleeps. */
    timer_hw->dbgpause = 0;

    /* 252 MHz pairs with MODE_HSTX_CLK_DIV=2 to give clk_hstx = 126 MHz,
     * which is what 640x480@60 TMDS needs. ui_video_hstx.c also sets
     * clk_hstx explicitly, so the video path survives a different choice
     * here — but this is the pairing frank_core2u ships and is proven. */
    /* Defaults, unless the last boot was asked to try something else.
     *
     * The regulator is left alone at 252 MHz: that is within the
     * RP2350's stock operating point, and raising the core to 1.50 V for
     * it is a large overvolt against a 1.10 V nominal that pushes flash
     * and USB timing out of spec for nothing. frank-msx runs this same
     * clock on this same hardware without touching vreg. An overclock
     * past 252 is the case that justifies it, and then the flash
     * timings have to move with it. */
    /* The flash ceiling is 66, not 88, and that is a measured choice
     * rather than caution.
     *
     * set_flash_timings() derives an integer divisor from the system
     * clock against this ceiling, so the ceiling is what decides the
     * QSPI clock at every overclock. At 504 MHz a ceiling of 88 gives
     * divisor 6 and runs the flash at 84 MHz; 66 gives divisor 8 and
     * 63 MHz.
     *
     * On a Core 2U master, 84 MHz is past what the W25Q128 and this
     * layout will hold: the board prints its banner at 504 and then
     * takes a HardFault with CFSR and HFSR both zero — not a bad
     * pointer, an instruction fetch that came back wrong. With the
     * ceiling at 66 the same board booted and soaked clean, 129 passes,
     * no errors, and read *faster* overall (37.8 MB/s against 35.0 at
     * stock) because the core is doing more per second even though the
     * QSPI clock is lower.
     *
     * frank-msx ships FLASH_SPEED=66 for the same parts, which is the
     * other half of why an overclock that works there failed here. */
    /* Identify the flash before anything moves, and never again.
     *
     * This is load-bearing for every overclock. The read leaves XIP and
     * comes back through the bootrom, which restores its own XIP setup
     * rather than boot2's — survivable at the clock the board starts at,
     * fatal at 378 and 504. Doing it here, at the boot clock, means the
     * cache is warm before the first clock change and no later caller
     * ever issues the command again. See mem_test_flash_prime().
     *
     * Core 1 is not running yet, which is the other half of what this
     * call needs. */
    mem_test_flash_prime();

    /* The image's own clock (FRANK_BOOT_MHZ: 252, 378 or 504), at the
     * voltage the overclock ladder pairs with it - the default regulator
     * at 252, which is the stock operating point. */
    oc_request_t oc = { .cpu_mhz = FRANK_BOOT_MHZ,
                        .vreg_sel = FRANK_BOOT_MHZ > 252 ? oc_vreg_for_clock(FRANK_BOOT_MHZ) : 0,
                        .psram_mhz = 133, .flash_mhz = 66 };
    const bool overclocked = oc_request_take(&oc);

    /* A campaign boot arms the watchdog before the clock moves.
     *
     * This is the whole reason an unattended overclock search is safe:
     * a candidate that cannot start takes the board down before there is
     * any interface to say so, and without this the only recovery is a
     * person noticing and pulling the plug. With it, the board resets
     * itself, comes up at stock — the request was consumed on the way
     * in — and the campaign record still saying RUNNING is what tells
     * dlg_octune_resume() that the candidate died.
     *
     * Armed here rather than after stdio, because the failures worth
     * catching include the clock switch itself. */
    {
        oc_campaign_t camp;
        if (overclocked && oc_campaign_load(&camp) &&
            camp.state == OC_CAMP_RUNNING) {
            g_watchdog_armed = true;
            watchdog_enable(8000, false);
        } else {
            /* And off on every other boot, explicitly.
             *
             * The boot after a candidate that hung is exactly the boot
             * that does not arm it, and it is also the boot that arrives
             * out of a watchdog reset. If the timer were to survive that
             * reset still enabled, nothing here would pet it and the
             * board would reboot every eight seconds for ever — a
             * failure far worse than the hang this is guarding against,
             * and one that would look like the overclock having bricked
             * the board. One instruction to make it impossible. */
            watchdog_disable();
        }
    }

    /* The clock, the voltage and the flash timing: frank-sdk's
     * frank_clocks_apply(), which keeps the two rules this firmware found.
     *
     * Above 1.30 V the limit has to come off first, or the write is
     * refused and the clock then runs at stock voltage - which is how an
     * overclock fails in a way that looks like bad silicon rather than
     * like a setting.
     *
     * And the voltage goes back, every other boot, explicitly.
     *
     * This is not belt and braces. The clock lives in the PLL and is
     * reset by a warm reset, so a failed overclock comes back at 252 MHz
     * on its own - which is the recovery this whole mechanism promises.
     * The regulator does not: POWMAN sits in the always-on domain and a
     * watchdog reset does not touch it, so a voltage raised for one
     * overclocked boot stays raised for every boot after it.
     *
     * Measured on a Core 2U master over SWD: after one 1.65 V attempt,
     * PLL_SYS was back at 252 MHz and POWMAN VREG still read VSEL 0x14.
     * The board had been sitting at stock clock and a 50% overvolt for
     * half an hour, with nothing on screen saying so, and only a power
     * cycle would have cleared it. So the stock voltage, and the 1.30 V
     * ceiling back on with it (frank_clocks_apply does both for any
     * voltage under the ceiling, and frank-sdk's earliest init and its
     * reboot path do it too).
     *
     * The flash timing comes from the same divisor rule as before, with
     * the read delay kept inside its 3-bit field: at 504 MHz / 66 MHz the
     * old code wrote 8 there, which landed in a reserved bit and left a
     * read delay of 0. clk_peri moves from the USB PLL's 48 MHz to about
     * 126 MHz from clk_sys; the UART, SPI and I2C users all derive their
     * dividers from it at init. An unreachable clock falls back to
     * 252 MHz, the stock setting the video is built for. */
    const unsigned vreg = oc.vreg_sel ? oc.vreg_sel : VREG_VOLTAGE_DEFAULT;
    frank_clocks_apply(oc.cpu_mhz, vreg, oc.flash_mhz, -1);

    psram_set_max_freq(oc.psram_mhz);
    oc_request_note_applied(&oc);

    /* NOT overclocked for composite, and the reason is worth recording.
     *
     * frank-msx builds its composite images at 378 MHz because the
     * software TV encoder assembles a whole line inside a 33 us alarm at
     * 30 kHz and does not finish at 252. Reproducing that here does not
     * work: raising clk_sys late — once the mode is known — faults the
     * core outright, because stdio, USB and the PIOs have already been
     * configured from the old frequency. Raising it early from the
     * stored setting, which is what frank-msx effectively does, stops
     * this firmware booting at all when composite is selected.
     *
     * Leaving composite at 252 MHz is therefore the honest state: the
     * encoder streams continuously and a TV will not lock to it. That
     * is a worse outcome than a working picture and a better one than a
     * board that hangs the moment composite is chosen. */

    /* stdio, then up to 3 s for a USB CDC host to attach (a UART console
     * does not wait), frank-sdk's boot report (reset reason, the last
     * crash, clocks), its console commands and the stall watcher. */
    frank_init("frank-test", FIRMWARE_VERSION);

    printf("\n\nFRANK test firmware v%s   sys_clk %u MHz\n",
           FIRMWARE_VERSION, (unsigned)(clock_get_hz(clk_sys) / 1000000u));

    /* Both of these touch the QMI directly and must run with the other
     * core parked; video_open below is what wakes it. */
    /* The USB host first, because enumerating a keyboard takes long
     * enough to miss the boot window otherwise. Detection and the
     * benchmark below give it that time for free. */
#if !CFG_TUH_RPI_PIO_USB
    stage("usb host");
    ui_input_init_usb();
#endif

    /* Two markers rather than one, and they earn their place: reading
     * the settings sector re-enters XIP through the bootrom, which is
     * the most fragile thing this firmware does at a raised clock. When
     * an overclocked boot dies, knowing whether it got past this is the
     * first question — though note the UART FIFO is ~32 bytes, so the
     * last line printed is not always the last line reached. */
    stage("settings");
#ifndef FRANK_SKIP_SETTINGS
    {
        frank_settings_t cs;
        if (settings_load(&cs)) g_console_kept = (cs.console != 0u);
    }
#endif

    /* Bring-up: read every safe pin and print how it looks.
     *
     * A board is identified by a handful of pins whose idle state is
     * decided by what is soldered to them, and writing that signature
     * for a board nobody has measured is guesswork - which is how Z0pa
     * came to tie with core2 and get the wrong video backend. This dumps
     * the real thing so the descriptor can be written from it.
     *
     *   cmake -B bld -DPICO_BOARD=frank_gb -DFRANK_DUMP_PINSIG=1 */
#if FRANK_DUMP_PINSIG
    {
        extern pinsig_t pinsig_classify(unsigned pin);
        extern bool     pinsig_is_safe(unsigned pin);
        extern const char *pinsig_name(pinsig_t s);

        /* The connect-wait returns the moment the port is opened, which
         * is before the host is reading it, so the first output of the
         * boot goes into a buffer that is then overwritten - the dump
         * came through cut in half and interleaved with what followed.
         * A settle here is cheap and this is a bring-up build only. */
        sleep_ms(1500);

        printf("\n--- pin signature ---\n");
        for (unsigned pin = 0; pin < 48u; pin++) {
            if (!pinsig_is_safe(pin)) printf("  GP%-2u skipped\n", pin);
            else printf("  GP%-2u %s\n", pin, pinsig_name(pinsig_classify(pin)));
            /* Paced, because 48 lines back to back overrun the CDC
             * buffer and the first forty arrive as a stub. */
            stdio_flush();
            sleep_ms(20);
        }
        printf("--- end ---\n");
        stdio_flush();
    }
#endif

    stage("detect");
    detect_run(&g_detect);
    detect_report(&g_detect);
#if CFG_TUH_RPI_PIO_USB
    /* PIO-USB (the z0 and nano images): after detection, not before it.
     * Detection probes signature pins with plain GPIO and leaves them
     * so, and GP20 - the Nano's D+, in zeroFRANK's signature too - came
     * back detached from the PIO: the host ran on with an empty root
     * port. Here a keyboard may miss the boot's video-select window;
     * it is there for the menus. */
    stage("usb host");
    ui_input_init_usb();
#endif
    frank_console_add("rtc", cmd_rtc, "[set YYYY-MM-DD hh:mm:ss | backup | reg R [V]]: the wall clock");
    frank_console_add("sdprobe", cmd_sdprobe, "CS CLK MOSI MISO: the SD bring-up on these pins");
    frank_console_add("detect", cmd_detect, "the boot's board detection report again");
#if UI_INPUT_USB_HID
    frank_console_add("usb", cmd_usb, "the USB host: running, the root port, what enumerated");
#endif

    /* Pretend to be another board, for bring-up on a bench rig.
     *
     * Boards in this fleet share the video pins and often the chip, so
     * what separates them at boot is the descriptor, not the hardware.
     * A board that misbehaves in the field can therefore be reproduced
     * on whichever board has a debug probe on it, by borrowing its
     * descriptor. Off in every shipped image.
     *
     *   cmake -B bld -DPICO_BOARD=frank_gb -DFRANK_FORCE_BOARD=<id> */
#if defined(FRANK_FORCE_BOARD)
    {
        /* The value is a descriptor's `slug`, not the enum's number.
         * It was the number, which meant reading board_table.c and
         * counting to discover that FRANK Next is 9 — a count that moves
         * every time a board is added.
         *
         * The role is resolved rather than assumed, too. This asked for
         * FRANK_ROLE_SINGLE, which is NULL for every master and slave
         * descriptor, so forcing either half of a two-processor board
         * printed "no such board" and silently kept autodetect's answer. */
#define FRANK_FORCE_STR2(x) #x
#define FRANK_FORCE_STR(x)  FRANK_FORCE_STR2(x)
        const char *slug = FRANK_FORCE_STR(FRANK_FORCE_BOARD);
        const frank_board_id_t fid = frank_board_from_slug(slug);
        static const frank_role_t roles[] = {
            FRANK_ROLE_SINGLE, FRANK_ROLE_MASTER, FRANK_ROLE_SLAVE,
        };
        const frank_board_desc_t *forced = NULL;
        for (unsigned i = 0; !forced && i < count_of(roles); i++) {
            const frank_board_desc_t *c = frank_board_desc(fid, roles[i]);
            if (c && (c->mcu == g_detect.mcu || c->mcu == FRANK_MCU_ANY))
                forced = c;
        }
        if (forced) {
            printf("[detect] FRANK_FORCE_BOARD: posing as %s\n", forced->name);
            g_detect.board = forced;
        } else {
            printf("[detect] FRANK_FORCE_BOARD=%s: no such board for this MCU\n",
                   slug);
        }
    }
#endif

    /* Quieten the TurboSound before anything else claims the pins.
     *
     * An AY comes out of reset with its registers undefined and nothing
     * on these boards clears it except the R bit in the shift-register
     * word this firmware drives — so a board that was making a noise
     * when the reset button was pressed carries on making it, through
     * the reboot, until something writes to the chips. Reported as noise
     * after reset, and that is exactly what it was.
     *
     * Here rather than later because the shift register shares GP9-11
     * with I2S: doing it before the audio path exists means neither has
     * to know about the other. No-op on every board without a
     * TurboSound, which is all but one of them. */
    if (g_detect.board && (g_detect.board->caps & CAP_TURBOSOUND)) {
        stage("silence turbosound");
        audio_ts_silence(&g_detect);
    }

    /* Memory throughput, while core 1 is still parked. See
     * detect_benchmark() for why this cannot wait until the tests run. */
    led_ws2812_off(&g_detect);

#if defined(UI_INPUT_USB_HID)
    /* Point the master's USB at the keyboard ports. On a board whose mux
     * is a latch set from BOOT at RUN, BOOT+RUN leaves it on the USB-C
     * socket - which is how the BOOTSEL drive reached the computer - and
     * picotool's reboot does not clock it back. Pulsing the expander's
     * set input moves it to the hub; the host stack, already up, sees the
     * hub arrive as an ordinary attach. Every other expander bit stays
     * released. */
    if (g_detect.board && g_detect.i2c_pcf8574 &&
        g_detect.board->pins.xp_usb_hub != PIN_NC &&
        g_detect.board->pins.i2c_sda != PIN_NC &&
        g_detect.board->pins.i2c_scl != PIN_NC) {
        const unsigned sda = (unsigned)g_detect.board->pins.i2c_sda;
        const unsigned scl = (unsigned)g_detect.board->pins.i2c_scl;
        const uint8_t set = (uint8_t)~(1u << g_detect.board->pins.xp_usb_hub);
        const uint8_t idle = 0xFFu;
        i2c_bb_init(sda, scl);
        i2c_bb_write(sda, scl, 0x20u, &set, 1);
        sleep_ms(1);
        i2c_bb_write(sda, scl, 0x20u, &idle, 1);
        i2c_bb_release(sda, scl);
        printf("[usb] mux latched to the hub (expander P%d)\n",
               g_detect.board->pins.xp_usb_hub);
    }
#endif

    stage("benchmark");
    detect_benchmark(&g_detect);
    printf("  flash read %u KiB/s   psram w %u r %u KiB/s\n",
           (unsigned)g_detect.flash_read_kbps,
           (unsigned)g_detect.psram_write_kbps,
           (unsigned)g_detect.psram_read_kbps);

    /* The keyboard before the boot window, so there is something to
     * hold a key on. The window's only input used to be the console, and
     * on every board with PS/2 the mouse now takes GP0/GP1 from the
     * console UART — which left exactly those boards unable to choose a
     * video mode. */
    {
        const frank_pins_t *ip = g_detect.board ? &g_detect.board->pins : NULL;
        if (!FRANK_NO_PS2 && ip && ip->ps2_kb_clk != PIN_NC)
            ui_input_init_keyboard(ip->ps2_kb_clk);

        /* One source for both keyboards: ui_input_getchar() reads
         * whichever is present. Registered unconditionally, because a
         * USB keyboard is the only one some boards have and gating this
         * on the PS/2 pins left those boards unable to hold a key. */
        video_select_add_source(ui_input_getchar, "keyboard");

        /* And take the console away where it is not one. The PS/2 mouse
         * shares GP0/GP1 with UART0, so its power-up chatter arrives at
         * getchar() as characters; one of them landing on 'v' or 'c'
         * chooses a video mode nobody asked for.
         *
         * Only where there is a console UART to share. xt8086's header
         * no longer names one, and there is no PS/2 to collide with it
         * either. */
#if defined(PICO_DEFAULT_UART_RX_PIN) && defined(PICO_DEFAULT_UART_TX_PIN)
        if (ip && (ip->ps2_ms_dat == PICO_DEFAULT_UART_RX_PIN ||
                   ip->ps2_ms_clk == PICO_DEFAULT_UART_RX_PIN ||
                   ip->ps2_ms_dat == PICO_DEFAULT_UART_TX_PIN ||
                   ip->ps2_ms_clk == PICO_DEFAULT_UART_TX_PIN)) {
            printf("[video] UART0 is the PS/2 mouse here; not a key source\n");
            video_select_no_console();
        }
#endif
    }

    stage("video select");
    video_select_boot_window(g_detect.board, 2000, &g_choice);


    /* The boot window and the sticky setting both check the board's
     * capabilities, which is the wrong half of the question — a board
     * can have a composite socket this firmware has no code to drive.
     * Catching it here keeps a stored choice from silently falling back
     * to HDMI on every boot with no explanation. */
    if (g_choice.mode != VIDEO_AUTO &&
        !ui_video_mode_implemented(g_choice.mode)) {
        printf("[video] %s is wired on this board but not implemented "
               "in this firmware; using the build's output\n",
               frank_video_mode_name(g_choice.mode));
        g_choice.mode = VIDEO_AUTO;
    }

    /* A bring-up escape hatch, off in every shipped image. Selection
     * has several layers - a saved setting, a boot key, detection, the
     * board default - and when a board comes up dark it is not obvious
     * which of them chose, or whether any of them is at fault rather
     * than the HSTX driver underneath. This skips the lot and asks for
     * HDMI directly, which splits that question in one flash.
     *
     *   cmake -B bld -DPICO_BOARD=frank_gb -DFRANK_FORCE_VIDEO=1   (1=HDMI 2=VGA 3=composite) */
#if FRANK_FORCE_VIDEO
    printf("[video] FRANK_FORCE_VIDEO=%d: selection skipped\n",
           FRANK_FORCE_VIDEO);
    g_choice.mode   = (frank_video_mode_t)FRANK_FORCE_VIDEO;
    g_choice.source = VIDEO_CHOICE_DEFAULT;
#endif

    /* Which backend can serve this board is decided by where its
     * connector is, and only the descriptor knows. */
    {
#if defined(FRANK_VIDEO_BASE)
        /* Bring-up: force the pin base, and so which backend takes the
         * board, without waiting on detection to agree. A dark screen
         * otherwise has two possible causes - the wrong backend chosen,
         * or the right one not working - and this separates them in one
         * flash.
         *
         *   cmake -B bld -DPICO_BOARD=frank_gb -DFRANK_VIDEO_BASE=32 */
        printf("[video] FRANK_VIDEO_BASE=%d: detection overridden\n",
               FRANK_VIDEO_BASE);
        ui_video_set_pin_base(FRANK_VIDEO_BASE);
#else
        ui_video_set_pin_base(g_detect.board ? g_detect.board->pins.video_base : 12);
#endif
        ui_video_set_hdmi_pairs(g_detect.board ? g_detect.board->hdmi_pairs : 0);
        ui_video_set_cvbs_pin(g_detect.board ? g_detect.board->pins.cvbs : -1);
    }

    stage("video open");
    printf("[video] opening %s (%s)\n", frank_video_mode_name(g_choice.mode),
           video_choice_source_name(g_choice.source));
    frank_video_mode_t opened = ui_video_open(g_choice.mode);

    snprintf(g_mcu_line, sizeof(g_mcu_line), "%s rev %u",
             frank_mcu_class_name(g_detect.mcu), (unsigned)g_detect.chip_rev);
    snprintf(g_serial, sizeof(g_serial), "%02X%02X%02X%02X",
             g_detect.chip_id[0], g_detect.chip_id[1],
             g_detect.chip_id[2], g_detect.chip_id[3]);

    g_menubar = *ui_desktop_menus();
    g_desk.board_name  = g_detect.board ? g_detect.board->name : "Unknown";
    g_desk.mcu_name    = g_mcu_line;
    g_desk.video_name  = frank_video_mode_name(opened);
    g_desk.unit_serial = g_serial;
    g_desk.manual_note = g_detect.board ? g_detect.board->manual_note : NULL;
    g_desk.selected    = -1;

    ui_desktop_set_cmd_checked(CMD_CONSOLE, g_console_kept);
    gate_menus();
    clock_refresh();      /* so the first frame already has it */

    /* Composite renders its own text page rather than a scaled copy of
     * the desktop — see ui_video_tv.c. It needs the same state the
     * desktop draws from, so hand it the pointer. Harmless on the other
     * backends, which never look at it. */
    {
        extern void ui_video_tv_set_desktop(const ui_desktop_t *d);
        extern void ui_video_tv_set_menubar(const ui_menubar_t *mb);
        ui_video_tv_set_desktop(&g_desk);
        ui_video_tv_set_menubar(&g_menubar);
    }

    stage("link");
    tests_link_init(&g_detect);

    stage("input");
    {
        const frank_pins_t *ip = g_detect.board ? &g_detect.board->pins : NULL;
        const int kbd = (!FRANK_NO_PS2 && ip && ip->ps2_kb_clk != PIN_NC) ? ip->ps2_kb_clk : -1;

        /* The PS/2 mouse, even though it costs the console.
         *
         * On every FRANK board that has PS/2 the mouse is GP0/GP1, which
         * is also UART0. This started out declining to take those pins,
         * on the reasoning that a diagnostic firmware needs its console
         * more than a pointer. That was the wrong way round: testing the
         * PS/2 mouse is the whole reason the port is on the board, and a
         * rig that quietly refuses to exercise a connector is not doing
         * its job. The console survives on every board without PS/2, and
         * the screen is the primary output regardless.
         *
         * Said out loud on the way past, while the console still
         * works. */
        int mouse = (!FRANK_NO_PS2 && ip && ip->ps2_ms_clk != PIN_NC) ? ip->ps2_ms_clk : -1;
        if (mouse >= 0 && ip->uart_tx != PIN_NC &&
            (ip->uart_tx == mouse || ip->uart_rx == mouse ||
             ip->uart_tx == mouse + 1 || ip->uart_rx == mouse + 1)) {

            /* Unless the operator asked to keep it. Holding U in the boot
             * window says the console is worth more than the pointer on
             * this run — debugging over a serial line, mostly, where
             * losing stdout the moment the interface comes up is the
             * difference between a session and a guess. The mouse can be
             * exercised on a boot where nobody is watching the UART. */
            if (video_select_console_kept() || g_console_kept) {
                printf("[input] console kept (%s): PS/2 mouse left off\n",
                       video_select_console_kept() ? "U held" : "stored setting");
                mouse = -1;
            } else {
                printf("[input] PS/2 mouse takes GP%d/%d from the console UART; "
                       "this is the last line you will see (hold U at boot to "
                       "keep it)\n", mouse, mouse + 1);
                stdio_flush();
                sleep_ms(20);
            }
        }

        ui_input_init(kbd, mouse);
    }
    printf("[input] keyboard:%s  mouse:%s\n",
           ui_input_keyboard_connected() ? "yes" : "no",
           ui_input_mouse_connected() ? "yes" : "no");

    /* A campaign owns the boot it was started from.
     *
     * The suite is skipped on those boots, deliberately: the soak is the
     * test, running everything else would add half a minute per rung to
     * a run whose whole appeal is that it finishes while you make tea,
     * and several of the rows are dialogs that wait for a person.
     *
     * This either reboots into the next candidate and does not return,
     * or falls through with the result on screen. */
    {
        oc_campaign_t camp;
        /* RUNNING is a boot that carried a candidate; SHOWING is the
         * stock-clock boot between two of them, where the table is held
         * up long enough to read. Both belong to the campaign and
         * neither should fall through to the test suite. */
        if (oc_campaign_load(&camp) && (camp.state == OC_CAMP_RUNNING ||
                                        camp.state == OC_CAMP_SHOWING)) {
            const dlg_ctx_t ctx = { .detect = &g_detect,
                                    .paint_background = paint_desktop };
            stage("overclock auto-test");
            dlg_octune_resume(&ctx, overclocked);
            /* Said twice. dlg_octune_resume() disables it on every path
             * that ends a campaign, and this is the one line that has to
             * be true whatever happened in there: from here on the board
             * is in an ordinary session and must not reset itself. */
            g_watchdog_armed = false;
            watchdog_disable();
            redraw();
        }
    }

    stage("tests");
    run_all();

    /* ---------------------------------------------------------------
     * Event loop.
     *
     * Keyboard first and completely: Alt+F/B/V/T/W open menus, arrows
     * navigate, Enter activates, Esc closes. Every command in the menu
     * bar is reachable without a pointer, because on `zerofrank` and the core2
     * halves there is no pointing device to reach it with.
     * --------------------------------------------------------------- */
    while (true) {
        ui_input_task();

        /* ---- pointer ---- */
        const ui_pointer_t *pt = ui_input_pointer();
        if (pt->present) {
            if (pt->moved) g_dirty = true;

            if (pt->moved && g_menubar.open >= 0) {
                int it = ui_menubar_hit_item(&g_menubar, pt->x, pt->y);
                if (it >= 0 && it != g_menubar.highlight) {
                    g_menubar.highlight = it;
                }
            }

            if (pt->pressed) {
                int m = ui_menubar_hit(&g_menubar, pt->x, pt->y);
                if (m >= 0) {
                    /* Click the open menu's own title to close it. */
                    g_menubar.open = (m == g_menubar.open) ? -1 : m;
                    g_menubar.highlight = -1;
                    if (g_menubar.open >= 0) ui_menubar_move(&g_menubar, +1);
                } else if (g_menubar.open >= 0) {
                    int it = ui_menubar_hit_item(&g_menubar, pt->x, pt->y);
                    if (it >= 0) {
                        g_menubar.highlight = it;
                        int cmd = ui_menubar_current_cmd(&g_menubar);
                        g_menubar.open = -1; g_menubar.highlight = -1;
                        do_command(cmd);
                    } else {
                        g_menubar.open = -1; g_menubar.highlight = -1;
                    }
                } else {
                    /* The scroll bar first: a click that lands on it is
                     * not a click on the row behind it. */
                    const int f = ui_desktop_scroll_hit(&g_desk, pt->x, pt->y,
                                                        true, false);
                    if (f >= 0) {
                        g_desk.first_visible = f;
                    } else {
                        int row = hit_row(pt->x, pt->y);
                        if (row >= 0) g_desk.selected = row;
                    }
                }
                g_dirty = true;
            }

            /* Dragging the thumb. Only while the button is down and only
             * on the bar, so a drag that started on a row cannot end up
             * scrolling the list out from under it. */
            if (pt->button && !pt->pressed) {
                const int f = ui_desktop_scroll_hit(&g_desk, pt->x, pt->y,
                                                    false, true);
                if (f >= 0 && f != g_desk.first_visible) {
                    g_desk.first_visible = f;
                    g_dirty = true;
                }
            }

            if (pt->wheel) { scroll_by(-pt->wheel); g_dirty = true; }
        }

        /* ---- keyboard ---- */
        int k = ui_input_getkey();
        if (k != UI_KEY_NONE) {
            g_dirty = true;

            /* F1 before anything else, including an open menu: it is
             * the one key whose whole job is working when the operator
             * does not know what else does. */
            if (k == UI_KEY_F1) {
                g_menubar.open = -1; g_menubar.highlight = -1;
                do_command(CMD_HELP);
            } else if (k & UI_KEY_ALT) {
                int m = ui_menubar_find_alt(&g_menubar, (char)(k & 0xFF));
                if (m >= 0) {
                    g_menubar.open = (m == g_menubar.open) ? -1 : m;
                    g_menubar.highlight = -1;
                    if (g_menubar.open >= 0) ui_menubar_move(&g_menubar, +1);
                    g_menu_only = true;
                }
            } else if (g_menubar.open >= 0) {
                /* A menu is down: it owns the keyboard. */
                switch (k) {
                    case UI_KEY_ESC:
                        g_menubar.open = -1; g_menubar.highlight = -1;
                        g_menu_only = true;
                        break;
                    case UI_KEY_UP:    ui_menubar_move(&g_menubar, -1);  g_menu_only = true; break;
                    case UI_KEY_DOWN:  ui_menubar_move(&g_menubar, +1);  g_menu_only = true; break;
                    case UI_KEY_LEFT:  ui_menubar_cycle(&g_menubar, -1); g_menu_only = true; break;
                    case UI_KEY_RIGHT: ui_menubar_cycle(&g_menubar, +1); g_menu_only = true; break;
                    case UI_KEY_ENTER: {
                        int cmd = ui_menubar_current_cmd(&g_menubar);
                        printf("[ui] enter: menu %d item %d -> cmd %d\n",
                               g_menubar.open, g_menubar.highlight, cmd);
                        g_menubar.open = -1; g_menubar.highlight = -1;
                        do_command(cmd);
                        break;
                    }
                    default: {
                        /* A bare letter picks the item whose equivalent
                         * it is, so ^H works with or without the menu
                         * open — which is what people expect of both. */
                        int cmd = cmd_for_key(k);
                        if (cmd) {
                            g_menubar.open = -1; g_menubar.highlight = -1;
                            do_command(cmd);
                        }
                        break;
                    }
                }
            } else {
                switch (k) {
                    case UI_KEY_UP:   move_selection(-1); break;
                    case UI_KEY_DOWN: move_selection(+1); break;
                    /* A page is what is on screen. Ten was a guess that
                     * happened to be close while every row was twenty
                     * pixels tall, and stopped being close when they
                     * were not. */
                    case UI_KEY_PGUP: move_selection(-ui_desktop_rows_shown()); break;
                    case UI_KEY_PGDN: move_selection(+ui_desktop_rows_shown()); break;
                    case UI_KEY_HOME: g_desk.selected = 0; scroll_to_selection(); break;
                    case UI_KEY_END:  g_desk.selected = (int)g_results.count - 1;
                                      scroll_to_selection(); break;
                    case UI_KEY_ENTER: do_command(CMD_RUN_SELECTED); break;
                    case UI_KEY_ESC:   g_desk.selected = -1; break;
            case '#':
                printf("[perf] vsync=%u swaps_timed_out=%u "
                       "full_redraws=%u menu_redraws=%u\n",
                       (unsigned)ui_hstx_vsync_count,
                       (unsigned)ui_hstx_swap_timeouts,
                       (unsigned)g_full_redraws, (unsigned)g_menu_redraws);
                break;
                    default: {
                        int cmd = cmd_for_key(k);
                        if (cmd) do_command(cmd);
                        else if (k == '?') print_help();
                        break;
                    }
                }
            }
        }

        /* Keep looking for a slave that was not there.
         *
         * Nothing on this board lets the master power-cycle the slave, so
         * one that boots late, gets reflashed, or reboots on its own has
         * to be noticed rather than forced into step. */
        /* The clock. Polled rather than interrupt-driven because it is a
         * bit-banged bus and a few hundred microseconds every five
         * seconds is not worth an alarm; the display only changes when
         * the minute does. */
        static absolute_time_t next_clock_poll;
        if (absolute_time_diff_us(get_absolute_time(), next_clock_poll) < 0) {
            next_clock_poll = make_timeout_time_ms(5000);
            clock_refresh();
        }

        static absolute_time_t next_link_probe;
        if (absolute_time_diff_us(get_absolute_time(), next_link_probe) < 0) {
            next_link_probe = make_timeout_time_ms(5000);
            /* The slave's rows are in Tests > Slave now, so a slave
             * that turns up is reported rather than re-run into a list
             * that does not show them. */
            if (tests_link_poll())
                printf("[link] slave appeared - Tests > Slave to run it\n");
        }

        if (g_dirty) {
            if (g_menu_only) redraw_menu_area(); else redraw();
            g_menu_only = false;
        }
        sleep_ms(5);
    }
}
