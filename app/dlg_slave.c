/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * dlg_slave.c — Tests > Slave.
 *
 * The second processor's rows, off the main screen: the link, its soak,
 * the two resets, and what the slave reports about hardware only it can
 * reach (FRANK Next rev B's RM2). On the boards that have a slave they
 * were a third of the main list and most of its running time - the soak
 * alone is thirty seconds - and they answer a different question from
 * the rest, which is about this chip's own peripherals.
 *
 * The rows run when the dialog opens, in order, because "RM2 WiFi"
 * reports what "Processor link" collected. R runs them again. Esc leaves
 * between rows, never during one: a test owns its pins while it runs.
 */

#include "dlgs.h"

#include "registry.h"
#include "ui_desktop.h"
#include "ui_gfx.h"
#include "ui_input.h"
#include "ui_video.h"
#include "ui_textpage.h"
#include "ui_window.h"

#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#define DLG_W   470
#define ROW_H    14
#define ROWS_MAX 12

/* The same lines for the text-page outputs, which do not scan the surface
 * this draws into - see ui_textpage_modal(). */
static char        s_tp[ROWS_MAX + 1][48];
static const char *s_tp_lines[ROWS_MAX + 1];

static uint8_t state_ink(ui_test_state_t st) {
    switch (st) {
        case TEST_PASS:  return UI_OK;
        case TEST_FAIL:  return UI_FAIL;
        case TEST_RUNNING: return UI_ACCENT;
        default:         return UI_GREY_5;
    }
}

static const char *state_word(ui_test_state_t st) {
    switch (st) {
        case TEST_PASS:    return "pass";
        case TEST_FAIL:    return "FAIL";
        case TEST_RUNNING: return "running";
        case TEST_NORUN:   return "could not run";
        case TEST_PENDING: return "waiting";
        default:           return "-";
    }
}

static void draw(const dlg_ctx_t *c, const registry_results_t *r, bool busy) {
    ui_surface_t *s = ui_video_surface();

    const unsigned n = r->count < ROWS_MAX ? r->count : ROWS_MAX;
    for (unsigned i = 0; i < n; i++) {
        snprintf(s_tp[i], sizeof(s_tp[i]), "%-17s %s", r->rows[i].name,
                 r->detail[i][0] ? r->detail[i] : state_word(r->rows[i].state));
        s_tp_lines[i] = s_tp[i];
    }
    ui_textpage_modal("Slave", s_tp_lines, (int)n, -1,
                      busy ? "Esc stops after this test" : "R again   Esc close");

    c->paint_background();

    const int list_h = (int)(n ? n : 1) * ROW_H;
    const int h = UI_TITLE_H + UI_WIN_PAD + DLG_TOP + 22 + list_h
                + DLG_FOOT + DLG_BOT + UI_WIN_PAD;
    const int x = (s->w - DLG_W) / 2;
    const int y = (s->h - h) / 2 - 10;

    ui_window_t win = {
        .x = x, .y = y, .w = DLG_W, .h = h,
        .title = "Slave", .active = true,
        .closable = false, .shadow = true,
    };
    ui_window_draw(s, &win);

    int cx, cy, cw, chh;
    ui_window_content(&win, &cx, &cy, &cw, &chh);
    cx += DLG_INSET; cw -= 2 * DLG_INSET; cy += DLG_TOP;

    char line[64];
    if (busy)
        snprintf(line, sizeof(line), "Running...");
    else
        snprintf(line, sizeof(line), "%u passed, %u failed, %u could not run",
                 r->passed, r->failed, r->norun);
    ui_text(s, cx, cy, line, busy ? UI_GREY_5 : (r->failed ? UI_FAIL : UI_OK));
    ui_separator(s, cx, cy + 14, cw);

    int ly = cy + 22;
    if (!n) ui_text(s, cx, ly, "No slave tests for this board.", UI_GREY_5);
    for (unsigned i = 0; i < n; i++, ly += ROW_H) {
        const ui_test_state_t st = r->rows[i].state;
        ui_text(s, cx, ly, r->rows[i].name, UI_BLACK);
        const char *d = r->detail[i][0] ? r->detail[i] : state_word(st);
        ui_text(s, cx + cw - ui_text_width(d), ly, d, state_ink(st));
    }

    ui_text(s, cx, ly + 6, busy ? "Esc stops after this test"
                                : "R runs them again, Esc closes", UI_GREY_5);
    ui_clip_reset(s);
    ui_video_present();
}

/* One pass over the rows. False when the operator asked to stop. */
static bool run_rows(const dlg_ctx_t *c, registry_results_t *r) {
    const detect_result_t *d = c->detect;
    registry_prepare(r, d, REG_SLAVE);
    draw(c, r, true);

    for (unsigned i = 0; i < r->count; i++) {
        ui_input_task();
        for (int k = ui_input_getkey(); k != UI_KEY_NONE; k = ui_input_getkey())
            if (k == UI_KEY_ESC) return false;

        r->rows[i].state = TEST_RUNNING;
        draw(c, r, true);
        registry_run_one(r, i, d, NULL);
        printf("  %-16s %s\n", r->rows[i].name,
               r->detail[i][0] ? r->detail[i] : "-");
        stdio_flush();
    }
    printf("[slave] %u passed, %u failed, %u could not run\n",
           r->passed, r->failed, r->norun);
    return true;
}

void dlg_slave(const dlg_ctx_t *c, registry_results_t *r) {
    const detect_result_t *d = c->detect;
    if (!d || !d->board || d->board->id == FRANK_BOARD_UNKNOWN) return;

    ui_input_task();
    while (ui_input_getkey() != UI_KEY_NONE) { }
    ui_cursor_overlay_reset();

    bool open = run_rows(c, r);
    draw(c, r, false);

    while (open) {
        ui_input_task();
        int k = ui_input_getkey();
        while (k != UI_KEY_NONE) {
            if (k == UI_KEY_ESC || k == UI_KEY_ENTER) open = false;
            else if (k == 'r' || k == 'R') {
                open = run_rows(c, r);
                draw(c, r, false);
            }
            k = ui_input_getkey();
        }
        const ui_pointer_t *pt = ui_input_pointer();
        if (pt->moved && pt->present) ui_cursor_overlay_move(pt->x, pt->y);
        sleep_ms(10);
    }
    ui_textpage_modal_clear();
}
