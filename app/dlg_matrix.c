/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * dlg_matrix.c — a board's own keyboard, scanned straight off its pins.
 *
 *
 * WHAT IT IS FOR
 *
 * FRANK ZX carries forty MX switches wired to GPIOs with nothing in
 * between: no controller, no protocol, no byte to count. A switch that
 * was never soldered, a diode in backwards, a cracked trace to one
 * column - all of them look like a key that does not answer, and the
 * only way to find them is to press every key. So this is dlg_keys.c's
 * argument applied to the board itself: draw the keys, light what is
 * held, and let the operator sweep the lot.
 *
 * Unlike that dialog, this one remembers. A key stays marked once it has
 * answered, and the count says how many of the forty have, because on a
 * forty-key board the question at the end of the sweep is "which ones
 * did I not see" - and a matrix fault is a pattern, not a key. A whole
 * column that never lit is one GPIO or one trace, and the column's pin is
 * printed above it so the pattern names the place to probe.
 *
 *
 * THE SCAN
 *
 * Each key is a switch from its row to a 1N4148W whose cathode is on the
 * key's column. Drive one column low, and any held key in it pulls its
 * row low through the diode; every other column is released to its
 * pull-up, and its diodes are reverse-biased whatever is held. So one
 * column at a time, rows read with the pads' own pull-ups, and as many
 * keys at once as anyone has fingers - the diodes are what makes that
 * true, and a missing one is what makes it false.
 *
 * Nothing is ever driven high. A column is either pulled low or released,
 * which means a column shorted to something cannot be fought.
 *
 *
 * WHAT THE SCAN CAN SAY ON ITS OWN
 *
 * Three things, without a key being pressed, because each one would
 * otherwise show up as a confusing pattern of lights:
 *
 *   - a row reading low with every column released is a short to ground
 *     on that row, which hides every key on it - so the scan leaves that
 *     row out rather than lighting all ten, and says why
 *   - a column reading low with nothing driving it is the same thing on
 *     a column
 *   - a column that follows another one low is a short between the two,
 *     and their keys will light in pairs
 *
 * Those are on screen in red while they last. The rest - a stuck switch,
 * a dead key, a ghost - the lights already show.
 *
 *
 * GETTING OUT
 *
 * Esc on a USB or PS/2 keyboard, or the Close button. And from the board
 * itself, CAPS SHIFT and SPACE together - BREAK, on the machine this
 * keyboard is laid out for - closing when both are let go, so the two
 * keys still get to light first.
 */

#include "dlgs.h"

#include "ui_desktop.h"
#include "ui_gfx.h"
#include "ui_input.h"
#include "ui_textpage.h"
#include "ui_video.h"
#include "ui_window.h"

#include "hardware/gpio.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

/* The largest matrix this draws. frank_zx is 10 x 4, which is all there
 * is; the limits are here so a descriptor with more cannot index past
 * the end of anything. */
#define MAX_COLS 10
#define MAX_ROWS  4

#define KEY_W    40
#define KEY_H    30
#define KEY_GAP   4
#define LABEL_W  32      /* the row pins, left of the keys */

/* Long enough for a pull-up of tens of kilohms to win against a row's
 * worth of switch, diode and trace capacitance - measured in hundreds of
 * nanoseconds - with an order of magnitude to spare. Forty reads at this
 * spacing are well under a millisecond. */
#define SETTLE_US 10

/* Scans per frame. The window is drawn every 16 ms or so; scanning once
 * per frame would make a quick tap a coin toss, so the scan runs about
 * once a millisecond between frames and the frame shows what it saw. */
#define SCANS_PER_FRAME 16

/* The Spectrum's own legends, in the switches' order on the board:
 * K<row><col> on a plain 4x10 grid. The design files say where each
 * switch is and not what is printed on it, so these are the layout this
 * keyboard was drawn to - and if a cap says otherwise, the row and
 * column pins on screen are what to trust. */
static const char *const legend[MAX_ROWS][MAX_COLS] = {
    { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0" },
    { "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P" },
    { "A", "S", "D", "F", "G", "H", "J", "K", "L", "Enter" },
    { "Caps", "Z", "X", "C", "V", "B", "N", "M", "Sym", "Space" },
};

/* BREAK: CAPS SHIFT and SPACE, which are the two ends of the bottom row
 * on a Spectrum. Found by position rather than assumed, so a matrix of
 * another shape simply has no board-side exit. */
#define BREAK_ROW 3
#define BREAK_C1  0
#define BREAK_C2  9

typedef struct {
    int cols, rows;
    int col_base, row_base;
} matrix_t;

typedef struct {
    uint16_t held[MAX_ROWS];      /* bit c set: key (r,c) down now       */
    uint16_t seen[MAX_ROWS];      /* ...has been down since the dialog   */
                                  /*    opened                           */
    uint16_t row_low_idle;        /* bit r: row low, no column driven    */
    uint16_t col_low_idle;        /* bit c: column low, nothing driving  */
    int      short_a, short_b;    /* two columns that move together      */
} scan_t;

static int s_stop_x, s_stop_y, s_stop_w, s_stop_h;

static gpio_function_t s_was[MAX_COLS + MAX_ROWS];

/* ------------------------------------------------------------------ */
/* Pins                                                                */
/* ------------------------------------------------------------------ */

static void col_release(const matrix_t *m, int c) {
    const uint pin = (uint)(m->col_base + c);
    gpio_set_dir(pin, GPIO_IN);
    gpio_pull_up(pin);
}

static void col_drive_low(const matrix_t *m, int c) {
    const uint pin = (uint)(m->col_base + c);
    gpio_disable_pulls(pin);
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_OUT);
}

static void matrix_claim(const matrix_t *m) {
    for (int c = 0; c < m->cols; c++) {
        const uint pin = (uint)(m->col_base + c);
        s_was[c] = gpio_get_function(pin);
        gpio_init(pin);
        col_release(m, c);
    }
    for (int r = 0; r < m->rows; r++) {
        const uint pin = (uint)(m->row_base + r);
        s_was[MAX_COLS + r] = gpio_get_function(pin);
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_up(pin);
    }
}

/* Plain inputs with no pull, and whatever function each pad had before -
 * the state pinsig.c leaves a pad in, so nothing after this finds a pull
 * it did not ask for. */
static void matrix_release(const matrix_t *m) {
    for (int c = 0; c < m->cols; c++) {
        const uint pin = (uint)(m->col_base + c);
        gpio_set_dir(pin, GPIO_IN);
        gpio_disable_pulls(pin);
        if (s_was[c] != GPIO_FUNC_SIO && s_was[c] != GPIO_FUNC_NULL)
            gpio_set_function(pin, s_was[c]);
    }
    for (int r = 0; r < m->rows; r++) {
        const uint pin = (uint)(m->row_base + r);
        gpio_disable_pulls(pin);
        if (s_was[MAX_COLS + r] != GPIO_FUNC_SIO &&
            s_was[MAX_COLS + r] != GPIO_FUNC_NULL)
            gpio_set_function(pin, s_was[MAX_COLS + r]);
    }
}

static uint16_t read_rows(const matrix_t *m) {
    uint16_t low = 0;
    for (int r = 0; r < m->rows; r++)
        if (!gpio_get((uint)(m->row_base + r))) low |= (uint16_t)(1u << r);
    return low;
}

static uint16_t read_cols(const matrix_t *m) {
    uint16_t low = 0;
    for (int c = 0; c < m->cols; c++)
        if (!gpio_get((uint)(m->col_base + c))) low |= (uint16_t)(1u << c);
    return low;
}

/* One pass over the matrix. `held` is replaced; `seen` accumulates. */
static void scan(const matrix_t *m, scan_t *st) {
    /* Everything released first: what reads low now is not a key. */
    busy_wait_us_32(SETTLE_US);
    st->row_low_idle = read_rows(m);
    st->col_low_idle = read_cols(m);
    st->short_a = st->short_b = -1;

    uint16_t held[MAX_ROWS] = { 0 };

    for (int c = 0; c < m->cols; c++) {
        col_drive_low(m, c);
        busy_wait_us_32(SETTLE_US);

        const uint16_t rows = read_rows(m) & (uint16_t)~st->row_low_idle;
        for (int r = 0; r < m->rows; r++)
            if (rows & (1u << r)) held[r] |= (uint16_t)(1u << c);

        /* Any other column that went low with this one, and was not low
         * already, is wired to it. */
        const uint16_t followers = read_cols(m) & (uint16_t)~(1u << c)
                                 & (uint16_t)~st->col_low_idle;
        if (followers && st->short_a < 0) {
            st->short_a = c;
            for (int o = 0; o < m->cols; o++)
                if (followers & (1u << o)) { st->short_b = o; break; }
        }

        col_release(m, c);
    }

    for (int r = 0; r < m->rows; r++) {
        st->held[r]  = held[r];
        st->seen[r] |= held[r];
    }
}

static int count_bits(uint16_t v) {
    int n = 0;
    while (v) { n += v & 1u; v >>= 1; }
    return n;
}

static const char *key_name(int r, int c) {
    return (r < MAX_ROWS && c < MAX_COLS) ? legend[r][c] : "?";
}

/* ------------------------------------------------------------------ */
/* Status lines, shared by the window and the text page                */
/* ------------------------------------------------------------------ */

/* "Held: Q W E" or "Held: -". */
static void held_line(const matrix_t *m, const uint16_t *held, char *out,
                      unsigned len) {
    unsigned at = (unsigned)snprintf(out, len, "Held:");
    bool any = false;
    for (int r = 0; r < m->rows; r++)
        for (int c = 0; c < m->cols; c++) {
            if (!(held[r] & (1u << c))) continue;
            if (at + 8 >= len) return;
            at += (unsigned)snprintf(out + at, len - at, " %s", key_name(r, c));
            any = true;
        }
    if (!any) snprintf(out + at, len - at, " -");
}

/* "Seen 37/40, not yet: Q W E", or the whole count once it is complete.
 * The missing list is capped, because twelve names is past the point of
 * a list and into "press some keys first". */
static void seen_line(const matrix_t *m, const scan_t *st, char *out,
                      unsigned len) {
    int seen = 0;
    for (int r = 0; r < m->rows; r++) seen += count_bits(st->seen[r]);
    const int total = m->rows * m->cols;

    unsigned at = (unsigned)snprintf(out, len, "Seen %d/%d", seen, total);
    if (seen == total) {
        snprintf(out + at, len - at, " - every key has answered");
        return;
    }
    if (total - seen > 8) return;

    at += (unsigned)snprintf(out + at, len - at, ", not yet:");
    for (int r = 0; r < m->rows; r++)
        for (int c = 0; c < m->cols; c++) {
            if (st->seen[r] & (1u << c)) continue;
            if (at + 8 >= len) return;
            at += (unsigned)snprintf(out + at, len - at, " %s", key_name(r, c));
        }
}

/* The first wiring fault the scan found, or an empty string. */
static void fault_line(const matrix_t *m, const scan_t *st, char *out,
                       unsigned len) {
    out[0] = '\0';
    for (int r = 0; r < m->rows; r++)
        if (st->row_low_idle & (1u << r)) {
            snprintf(out, len, "Row %d (GP%d) is low with no column driven",
                     r, m->row_base + r);
            return;
        }
    for (int c = 0; c < m->cols; c++)
        if (st->col_low_idle & (1u << c)) {
            snprintf(out, len, "Column %d (GP%d) is low with nothing driving it",
                     c, m->col_base + c);
            return;
        }
    if (st->short_a >= 0 && st->short_b >= 0)
        snprintf(out, len, "Columns %d and %d (GP%d, GP%d) move together",
                 st->short_a, st->short_b,
                 m->col_base + st->short_a, m->col_base + st->short_b);
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

/* Green while held, as in dlg_keys.c. Pale green once it has answered
 * and been let go, so the sweep leaves a trail; grey for a key that has
 * not answered yet. */
static void draw_key(ui_surface_t *s, int x, int y, const char *label,
                     bool held, bool seen) {
    const uint8_t face = held ? UI_OK : seen ? UI_OK_L : UI_GREY_1;
    ui_plate(s, x, y, KEY_W, KEY_H, face);
    ui_frame(s, x, y, KEY_W, KEY_H, UI_GREY_4);

    const int tw = ui_text_width(label);
    ui_clip_set(s, x + 1, y + 1, KEY_W - 2, KEY_H - 2);
    ui_text(s, x + (KEY_W - tw) / 2, y + (KEY_H - 8) / 2, label,
            held ? UI_WHITE : UI_BLACK);
    ui_clip_reset(s);
}

static char s_tp[3][48];
static const char *s_tp_lines[3];

static void publish_textpage(const matrix_t *m, const scan_t *st,
                             const uint16_t *held) {
    held_line(m, held, s_tp[0], sizeof(s_tp[0]));
    seen_line(m, st, s_tp[1], sizeof(s_tp[1]));
    fault_line(m, st, s_tp[2], sizeof(s_tp[2]));
    for (int i = 0; i < 3; i++) s_tp_lines[i] = s_tp[i];
    ui_textpage_modal("ZX Keyboard", s_tp_lines, s_tp[2][0] ? 3 : 2, -1,
                      "press every key   Esc closes");
}

/* `held` is what to light, which is not st->held: it is everything held
 * at any point during the frame, so a tap shorter than a frame shows. */
static void draw(const dlg_ctx_t *c, const matrix_t *m, const scan_t *st,
                 const uint16_t *held) {
    ui_surface_t *s = ui_video_surface();
    publish_textpage(m, st, held);
    c->paint_background();

    const int grid_w = m->cols * (KEY_W + KEY_GAP) - KEY_GAP;
    const int grid_h = m->rows * (KEY_H + KEY_GAP) - KEY_GAP;
    const int inner_w = LABEL_W + grid_w;

    /* Intro, column pins, grid, then three status lines. */
    const int content_h = 14 + 12 + grid_h + 10 + 3 * 12;
    const int w = inner_w + 2 * DLG_INSET + 2 * UI_WIN_PAD;
    const int h = UI_TITLE_H + UI_WIN_PAD + DLG_TOP + content_h
                + DLG_FOOT + 18 + DLG_BOT + UI_WIN_PAD;
    const int x = (s->w - w) / 2;
    const int y = (s->h - h) / 2 - 10;

    ui_window_t win = {
        .x = x, .y = y, .w = w, .h = h,
        .title = "ZX Keyboard", .active = true,
        .closable = false, .shadow = true,
    };
    ui_window_draw(s, &win);

    int cx, cy, cw, chh;
    ui_window_content(&win, &cx, &cy, &cw, &chh);
    cx += DLG_INSET; cw -= 2 * DLG_INSET; cy += DLG_TOP;

    ui_text(s, cx, cy, "Press every key. Caps Shift + Space closes.",
            UI_GREY_5);

    /* Column pins above the grid, row pins to its left: a column that
     * never lights is one pin and one trace, and this says which. */
    char pin[8];
    const int gx = cx + LABEL_W;
    const int py = cy + 14;
    for (int col = 0; col < m->cols; col++) {
        snprintf(pin, sizeof(pin), "GP%d", m->col_base + col);
        const int tw = ui_text_width(pin);
        ui_text(s, gx + col * (KEY_W + KEY_GAP) + (KEY_W - tw) / 2, py,
                pin, UI_GREY_5);
    }

    const int gy = py + 12;
    for (int r = 0; r < m->rows; r++) {
        const int ky = gy + r * (KEY_H + KEY_GAP);
        snprintf(pin, sizeof(pin), "GP%d", m->row_base + r);
        ui_text(s, cx, ky + (KEY_H - 8) / 2, pin, UI_GREY_5);
        for (int col = 0; col < m->cols; col++)
            draw_key(s, gx + col * (KEY_W + KEY_GAP), ky, key_name(r, col),
                     held[r] & (1u << col), st->seen[r] & (1u << col));
    }

    char line[96];
    int ly = gy + grid_h + 10;
    held_line(m, held, line, sizeof(line));
    ui_text(s, cx, ly, line, UI_BLACK);
    ly += 12;
    seen_line(m, st, line, sizeof(line));
    ui_text(s, cx, ly, line, UI_GREY_5);
    ly += 12;
    fault_line(m, st, line, sizeof(line));
    if (line[0]) ui_text(s, cx, ly, line, UI_FAIL);

    s_stop_w = ui_button_width("Close");
    s_stop_h = 18;
    s_stop_x = x + w - UI_WIN_PAD - DLG_INSET - s_stop_w;
    s_stop_y = y + h - UI_WIN_PAD - DLG_BOT - 18;
    ui_button(s, s_stop_x, s_stop_y, s_stop_w, s_stop_h, "Close",
              true, false, true);

    ui_video_present();
}

/* ------------------------------------------------------------------ */
/* The dialog                                                          */
/* ------------------------------------------------------------------ */

void dlg_matrix(const dlg_ctx_t *c) {
    const detect_result_t *d = c->detect;
    if (!d || !d->board || !(d->board->caps & CAP_KBD_MATRIX)) return;

    const frank_pins_t *p = &d->board->pins;
    if (p->kbd_col_base == PIN_NC || p->kbd_row_base == PIN_NC) return;

    const matrix_t m = {
        .cols = p->kbd_col_len > MAX_COLS ? MAX_COLS : p->kbd_col_len,
        .rows = p->kbd_row_len > MAX_ROWS ? MAX_ROWS : p->kbd_row_len,
        .col_base = p->kbd_col_base,
        .row_base = p->kbd_row_base,
    };
    if (!m.cols || !m.rows) return;

    matrix_claim(&m);
    printf("[kbd] scanning %d columns on GP%d-%d, %d rows on GP%d-%d\n",
           m.cols, m.col_base, m.col_base + m.cols - 1,
           m.rows, m.row_base, m.row_base + m.rows - 1);

    scan_t st;
    memset(&st, 0, sizeof(st));
    st.short_a = st.short_b = -1;

    const bool has_break = m.rows > BREAK_ROW && m.cols > BREAK_C2;
    const uint16_t break_mask = (uint16_t)((1u << BREAK_C1) | (1u << BREAK_C2));
    bool break_armed = false;
    bool stop = false;

    char last_fault[96] = "";
    uint16_t prev_held[MAX_ROWS] = { 0 };

    ui_input_task();
    while (ui_input_getkey() != UI_KEY_NONE) { }

    while (!stop) {
        /* Several scans per frame, OR-ing what was held into this frame's
         * picture, so a tap between frames still lights. */
        uint16_t frame_held[MAX_ROWS] = { 0 };
        for (int i = 0; i < SCANS_PER_FRAME; i++) {
            scan(&m, &st);
            for (int r = 0; r < m.rows; r++) frame_held[r] |= st.held[r];
            sleep_ms(1);
        }

        /* The log gets every press, for a run done over a console - by
         * frame rather than by scan, so a switch that bounces for a few
         * milliseconds is one press and not five. */
        for (int r = 0; r < m.rows; r++) {
            const uint16_t down = frame_held[r] & (uint16_t)~prev_held[r];
            for (int col = 0; col < m.cols; col++)
                if (down & (1u << col))
                    printf("[kbd] %s down (row %d GP%d, col %d GP%d)\n",
                           key_name(r, col), r, m.row_base + r,
                           col, m.col_base + col);
        }
        memcpy(prev_held, frame_held, sizeof(prev_held));

        /* Faults once each, when they appear. */
        char fault[96];
        fault_line(&m, &st, fault, sizeof(fault));
        if (fault[0] && strcmp(fault, last_fault) != 0)
            printf("[kbd] %s\n", fault);
        snprintf(last_fault, sizeof(last_fault), "%s", fault);

        /* BREAK closes on release, so both keys light before it does.
         * Read from the latest scan rather than the frame's picture: the
         * picture still shows a key let go a moment ago. */
        if (has_break) {
            const uint16_t now = st.held[BREAK_ROW] & break_mask;
            if (now == break_mask) break_armed = true;
            else if (break_armed && !now) stop = true;
        }

        draw(c, &m, &st, frame_held);

        ui_input_task();
        int k = ui_input_getkey();
        while (k != UI_KEY_NONE) {
            if (k == UI_KEY_ESC) stop = true;
            k = ui_input_getkey();
        }

        const ui_pointer_t *pt = ui_input_pointer();
        if (pt->pressed &&
            pt->x >= s_stop_x && pt->x < s_stop_x + s_stop_w &&
            pt->y >= s_stop_y && pt->y < s_stop_y + s_stop_h)
            stop = true;
    }

    int seen = 0;
    for (int r = 0; r < m.rows; r++) seen += count_bits(st.seen[r]);
    printf("[kbd] closed, %d of %d keys seen\n", seen, m.rows * m.cols);

    matrix_release(&m);
    ui_textpage_modal_clear();
}
