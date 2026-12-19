/*
 * FRANK Core 2 — dual-RP2350 test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* Ported from frank_core2/firmware/master/src/diag_link.c, which is
 * validated on the hardware. The changes are confined to how it reports:
 * console_log() becomes printf(), and the fixed screen rows it used to
 * write into are gone — the registry owns the display now.
 *
 * The recovery logic is untouched, deliberately. It encodes things that
 * were learned from a board rather than reasoned out: that the three
 * mechanisms recover different failures, that a reset needs a backoff or
 * it becomes a reboot loop, and that a reset test has to see the slave
 * actually stop answering before it has proved anything. */

#include "link_diag.h"

#include "frank_core2u_board.h"
#include "link_bus.h"
#include "link_session.h"

#include "i2c_bb.h"

#include "hardware/clocks.h"
#include "pico/stdlib.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* One place to prefix and flush, so a link failure is legible in a log
 * that also carries test output. */
static void link_log(const char *fmt, ...) {
    va_list ap;
    printf("  [link] ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    stdio_flush();
}

/* The link owns pio0 outright: two SMs and both program slots. Audio
 * lives on pio1, the WS2812 heartbeat on pio2. */
#define LINK_PIO pio0

/* Dividers to sweep, 8.8 fixed point. 1.00 is the fastest the hardware
 * can go (sys_clk/4 bytes per second); the slower steps exist so a board
 * that fails at full rate still reports where it does work. */
static const uint16_t sweep_divs[] = {
    0x0100,  /* 1.00x */
    0x0140,  /* 1.25x */
    0x0180,  /* 1.50x */
    0x0200,  /* 2.00x */
};
#define SWEEP_COUNT (sizeof(sweep_divs) / sizeof(sweep_divs[0]))

/* The report reserves R_LINK_SWEEPS rows and diag_link_result_t reserves
 * that many slots; adding a divider without widening both would silently
 * drop the extra row off the screen. */
_Static_assert(SWEEP_COUNT == 4,
               "diag_link_result_t reserves four sweep slots");

/* Throughput runs stream this many 32 KiB blocks — 8 MiB, about 130 ms
 * at full rate. Long enough for the timer resolution to be irrelevant,
 * short enough that a four-point sweep stays interactive. */
#define THROUGHPUT_BLOCKS 256

/* Verified runs are shorter because every byte is compared on the CPU. */
#define VERIFY_BLOCKS 16

#define PING_ROUNDS 64

static link_t          g_link;
static link_session_t  g_session;

static uint8_t g_ctrl_tx[LINK_CTRL_BYTES] __attribute__((aligned(4)));
static uint8_t g_ctrl_rx[LINK_CTRL_BYTES] __attribute__((aligned(4)));

static bool g_want_rf;
void diag_link_want_rf(bool want) { g_want_rf = want; }
static uint8_t g_bulk_tx[LINK_BULK_BYTES] LINK_BULK_ALIGN;
static uint8_t g_bulk_rx[LINK_BULK_BYTES] LINK_BULK_ALIGN;

/* Hardware reset of the slave, where the board has the net for it.
 *
 * -1 when it does not, which is every board but FRANK Next. The Core 2
 * schematic draws GPIO43 to the slave's RUN and the copper is not there;
 * both ends are accessible pads, though — R3 pin 1 sits on the GPIO43
 * net and S4 pin 1 on the slave's RUN net — so one wire restores it, and
 * -DSLAVE_RESET_BODGE=ON declares that the wire is in.
 *
 * The pin is driven open-drain and NEVER driven high: to assert reset we
 * turn it into a low output, to release we return it to an input and let
 * the 10K pull-up do the work. Driving it high would fight the reset
 * button — which shorts RUN to ground — and put the whole pin drive
 * current through it every time somebody pressed it.
 *
 * Idle state is therefore also the safe state: at power-on, before any
 * firmware runs, the pin is an input and the slave is released. */
static int g_run_pin = -1;

/* Or an expander bit instead - FRANK Next rev B, where RUN is a PCF8574
 * pin. Its quasi-bidirectional port makes the same arrangement for free:
 * a 1 is a weak pull-up, so writing every bit high is "released", and
 * only the RUN bit is ever written low. P2/P3 on that board force the
 * USB mux and must stay high with the rest, or the master's own USB
 * moves. */
static struct { int bit; unsigned sda, scl; uint8_t addr; } g_run_xp = { -1 };

static bool run_available(void) { return g_run_pin >= 0 || g_run_xp.bit >= 0; }

static void xp_write(uint8_t v) {
    i2c_bb_init(g_run_xp.sda, g_run_xp.scl);
    i2c_bb_write(g_run_xp.sda, g_run_xp.scl, g_run_xp.addr, &v, 1);
    i2c_bb_release(g_run_xp.sda, g_run_xp.scl);
}

static void slave_reset_pin_init(int pin) {
    g_run_pin = pin;
    if (g_run_pin < 0) return;

    gpio_init((uint)g_run_pin);
    gpio_put((uint)g_run_pin, 0);           /* output register stays 0 */
    gpio_set_dir((uint)g_run_pin, GPIO_IN); /* ...but Hi-Z until we assert */
}

static void slave_reset_assert(void) {
    if (g_run_pin >= 0) gpio_set_dir((uint)g_run_pin, GPIO_OUT);   /* pull RUN low */
    else if (g_run_xp.bit >= 0) xp_write((uint8_t)~(1u << g_run_xp.bit));
}

static void slave_reset_release(void) {
    if (g_run_pin >= 0) gpio_set_dir((uint)g_run_pin, GPIO_IN);    /* release to the pull-up */
    else if (g_run_xp.bit >= 0) xp_write(0xFFu);
}

static const char *run_name(void) {
    static char name[24];
    if (g_run_pin >= 0) snprintf(name, sizeof name, "GP%d", g_run_pin);
    else snprintf(name, sizeof name, "expander P%d", g_run_xp.bit);
    return name;
}

void diag_link_set_run_expander(unsigned sda, unsigned scl, uint8_t addr7, int bit) {
    g_run_xp.sda = sda; g_run_xp.scl = scl;
    g_run_xp.addr = addr7; g_run_xp.bit = bit;
}

/* Long enough for an RP2350 to notice — it needs microseconds — and
 * short enough to stay a pulse rather than a hold. The reset test below
 * asserts for far longer than this on purpose. */
static void slave_reset_pulse(void) {
    if (!run_available()) return;
    slave_reset_assert();
    sleep_ms(2);
    slave_reset_release();
    sleep_ms(5);
}

void diag_link_init(int slave_run_pin, bool b_mirrored) {
    const link_pins_t pins = {
        .tx = {M_LINK_A_DATA_BASE, M_LINK_A_CLK, M_LINK_A_VALID, false},       /* we transmit on bus A */
        .rx = {M_LINK_B_DATA_BASE, M_LINK_B_CLK, M_LINK_B_VALID, b_mirrored},  /* we receive on bus B  */
        .db_out = M_LINK_DB_OUT, .db_in = M_LINK_DB_IN,
        .fs = M_LINK_FS, .fs_is_output = true,   /* master drives FS */
    };
    link_init_pins(&g_link, LINK_PIO, &pins);

    /* Both sides fill their transmit buffer with the same pattern from
     * the same seed, so each can verify what it receives without the
     * pattern ever crossing the wire as reference data. */
    link_bulk_pattern(g_bulk_tx, LINK_BULK_BYTES, 0x12345678u);

    g_session.link    = &g_link;
    g_session.ctrl_tx = g_ctrl_tx;
    g_session.ctrl_rx = g_ctrl_rx;
    g_session.bulk_tx = g_bulk_tx;
    g_session.bulk_rx = g_bulk_rx;
    g_session.seq     = 0;
    g_session.handshake_timeout_us = 0;

    /* The bodge overrides an absent net, not a present one: a board that
     * names its own RUN pin is describing copper, and a build flag
     * should not be able to contradict it. */
#if SLAVE_RESET_BODGE
    if (slave_run_pin < 0) slave_run_pin = M_LINK_SLAVE_RUN;
#endif
    slave_reset_pin_init(slave_run_pin);
}

/* Ask the slave to switch to `q88` and follow it there. The slave
 * acknowledges at the old rate and only then re-divides, so both sides
 * change over on the same message boundary. */
static bool set_rate(uint16_t q88) {
    if (!link_m_send_ctrl(&g_session, LINK_OP_RATE, q88, 0, NULL, 0)) return false;
    if (!link_m_recv_ctrl(&g_session)) return false;
    if (((const link_hdr_t *)g_ctrl_rx)->op != LINK_OP_RATE_ACK) return false;

    link_set_bulk_clkdiv(&g_link, (float)q88 / 256.0f);
    return true;
}

static uint32_t rate_from(uint64_t bytes, uint32_t us) {
    if (!us) return 0;
    return (uint32_t)((bytes * 1000000ull) / us);
}

void diag_link_run(diag_link_result_t *out) {
    memset(out, 0, sizeof(*out));

    /* ---- Handshake ---- */
    link_log("link: saying hello to slave...");

    /* Retry, and say which step failed.
     *
     * "no response" covers three different faults — the doorbell never
     * went out, the answer never came back, or something other than a
     * HELLO_ACK arrived — and they point at different halves of the
     * link. A single line that cannot tell them apart is how a
     * reconnect probe succeeding and the very next HELLO failing looked
     * like the same problem twice. */
    bool hello_ok = false;
    for (int attempt = 0; attempt < 3 && !hello_ok; attempt++) {
        if (attempt) {
            link_log("hello: retry %d after resync", attempt);
            link_m_resync(&g_session);
            sleep_ms(50);
        }

        if (!link_m_send_ctrl(&g_session, LINK_OP_HELLO, 0, 0, NULL, 0)) {
            link_log("hello: send failed (slave not taking the doorbell)");
            continue;
        }
        if (!link_m_recv_ctrl(&g_session)) {
            link_log("hello: no reply within the handshake timeout");
            continue;
        }
        const uint8_t op = ((const link_hdr_t *)g_ctrl_rx)->op;
        if (op != LINK_OP_HELLO_ACK) {
            link_log("hello: unexpected op 0x%02X (wanted HELLO_ACK)",
                     (unsigned)op);
            continue;
        }
        hello_ok = true;
    }

    if (!hello_ok) {
        link_log("link: no response from slave after 3 attempts");
        return;
    }

    out->contacted = true;
    memcpy(&out->slave_info, g_ctrl_rx + sizeof(link_hdr_t),
           sizeof(out->slave_info));
    link_log("link: slave up, %u MHz, proto ok",
                (unsigned)(out->slave_info.sys_clk_hz / 1000000u));

    /* ---- Remote peripheral self-test ---- */
    link_log("link: requesting slave self-test...");
    if (link_m_send_ctrl(&g_session, LINK_OP_SELFTEST, 0, 0, NULL, 0) &&
        link_m_recv_ctrl(&g_session) &&
        ((const link_hdr_t *)g_ctrl_rx)->op == LINK_OP_SELFTEST_ACK) {
        memcpy(&out->slave_mem, g_ctrl_rx + sizeof(link_hdr_t),
               sizeof(out->slave_mem));
        out->slave_mem_valid = true;
        link_log("link: slave self-test received");
    } else {
        link_log("link: slave self-test timed out");
    }

    /* ---- The slave's radio ---- */
    if (g_want_rf) {
        if (link_m_send_ctrl(&g_session, LINK_OP_RF, 0, 0, NULL, 0) &&
            link_m_recv_ctrl(&g_session) &&
            ((const link_hdr_t *)g_ctrl_rx)->op == LINK_OP_RF_ACK) {
            memcpy(&out->slave_rf, g_ctrl_rx + sizeof(link_hdr_t),
                   sizeof(out->slave_rf));
            out->slave_rf_valid = true;
            link_log("link: slave radio status %u", (unsigned)out->slave_rf.status);
        } else {
            link_log("link: slave radio query timed out");
        }
    }

    /* ---- Latency ---- */
    if (link_m_ping(&g_session, PING_ROUNDS, &out->rtt_ns)) {
        link_log("link: ctrl round-trip %u.%02u us",
                    (unsigned)(out->rtt_ns / 1000),
                    (unsigned)((out->rtt_ns % 1000) / 10));
    } else {
        /* Used to fail silently, which mattered: a half-finished ping
         * leaves the doorbells out of step and the next exchange fails
         * for reasons that look unrelated. */
        link_log("link: ping failed - resyncing");
        link_m_resync(&g_session);
    }

    /* ---- Rate sweep ---- */
    out->all_passed = true;
    out->sweep_count = SWEEP_COUNT;

    for (unsigned i = 0; i < SWEEP_COUNT; i++) {
        uint16_t q88 = sweep_divs[i];
        uint64_t bytes = (uint64_t)THROUGHPUT_BLOCKS * LINK_BULK_BYTES;
        uint32_t us = 0;

        out->sweep[i].clkdiv_q88 = q88;

        if (!set_rate(q88)) {
            link_log("link: slave refused divider %u.%02u",
                        q88 >> 8, ((q88 & 0xFF) * 100) >> 8);
            out->all_passed = false;
            continue;
        }

        link_log("link: %u.%02ux  streaming %u MiB each way...",
                    q88 >> 8, ((q88 & 0xFF) * 100) >> 8,
                    (unsigned)(bytes / (1024u * 1024u)));

        /* Master -> slave, gapless. */
        if (link_m_send_ctrl(&g_session, LINK_OP_BULK_M2S, THROUGHPUT_BLOCKS, 0, NULL, 0) &&
            link_m_bulk_send(&g_session, THROUGHPUT_BLOCKS, &us) &&
            link_m_recv_ctrl(&g_session)) {
            out->sweep[i].m2s_bytes_per_s = rate_from(bytes, us);
        } else {
            out->all_passed = false;
        }

        /* Slave -> master, gapless. */
        if (link_m_send_ctrl(&g_session, LINK_OP_BULK_S2M, THROUGHPUT_BLOCKS, 0, NULL, 0) &&
            link_m_bulk_recv(&g_session, THROUGHPUT_BLOCKS, &us)) {
            out->sweep[i].s2m_bytes_per_s = rate_from(bytes, us);
        } else {
            out->all_passed = false;
        }

        /* Both directions at once — the number the wiring was designed
         * for, and the one most likely to expose crosstalk. */
        if (link_m_send_ctrl(&g_session, LINK_OP_DUPLEX, THROUGHPUT_BLOCKS, 0, NULL, 0) &&
            link_m_duplex(&g_session, THROUGHPUT_BLOCKS, &us) &&
            link_m_recv_ctrl(&g_session)) {
            out->sweep[i].duplex_bytes_per_s = rate_from(bytes * 2, us);
        } else {
            out->all_passed = false;
        }

        /* Verified pass at the same rate: this is what decides "ok".
         *
         * A structural failure (the exchange never completed) is tracked
         * separately from byte errors rather than folded in as "+1".
         * Conflating them made a broken handshake look like two stray
         * bits, which is exactly the wrong conclusion to hand someone
         * chasing signal integrity. */
        uint32_t errors = 0;
        bool ran = true;
        link_bulk_result_t vr;

        if (link_m_send_ctrl(&g_session, LINK_OP_VERIFY_M2S, VERIFY_BLOCKS, 0, NULL, 0) &&
            link_m_integrity_send(&g_session, VERIFY_BLOCKS) &&
            link_m_recv_ctrl(&g_session) &&
            ((const link_hdr_t *)g_ctrl_rx)->op == LINK_OP_VERIFY_M2S_ACK) {
            memcpy(&vr, g_ctrl_rx + sizeof(link_hdr_t), sizeof(vr));
            errors += vr.byte_errors + vr.timeouts;
            if (vr.byte_errors)
                link_log("link: M->S %u bad bytes in %u KiB",
                            (unsigned)vr.byte_errors,
                            (unsigned)(vr.bytes / 1024u));
        } else {
            ran = false;
            link_log("link: M->S verify did not complete");
            link_m_resync(&g_session);
        }

        if (link_m_send_ctrl(&g_session, LINK_OP_VERIFY_S2M, VERIFY_BLOCKS, 0, NULL, 0) &&
            link_m_integrity_recv(&g_session, VERIFY_BLOCKS, &vr) &&
            link_m_recv_ctrl(&g_session)) {
            errors += vr.byte_errors + vr.timeouts;
            if (vr.byte_errors)
                link_log("link: S->M %u bad bytes in %u KiB",
                            (unsigned)vr.byte_errors,
                            (unsigned)(vr.bytes / 1024u));
        } else {
            ran = false;
            link_log("link: S->M verify did not complete");
            link_m_resync(&g_session);
        }

        out->sweep[i].byte_errors = errors;
        out->sweep[i].verify_ran  = ran;
        out->sweep[i].ok = ran && (errors == 0) &&
                           out->sweep[i].m2s_bytes_per_s &&
                           out->sweep[i].s2m_bytes_per_s;

        if (out->sweep[i].ok) {
            uint32_t agg = out->sweep[i].duplex_bytes_per_s;
            if (agg > out->best_bytes_per_s) out->best_bytes_per_s = agg;
        } else {
            out->all_passed = false;
        }
    }

    /* Leave the link parked at full rate for whatever runs next. */
    set_rate(0x0100);

}

/* Idle ticks to skip after issuing a reset, at 5 s per tick. The slave
 * needs a second or two to boot and self-test; three ticks is generous
 * without making a genuinely absent slave slow to notice. */
#define RECONNECT_BACKOFF_TICKS 3

/* And after a RUN pulse, which is a cold boot: the slave runs its USB
 * wait and its eight-step attach window before it serves anything, so
 * the master has to sit out roughly nine seconds rather than two. */
#define RECONNECT_BACKOFF_TICKS_COLD 4

bool diag_link_try_reconnect(void) {
    static uint32_t fails;
    static uint32_t backoff;

    /* Short patience: this runs from the idle loop several times a
     * minute, and two seconds per doorbell would make the console feel
     * wedged whenever no slave is fitted. */
    g_session.handshake_timeout_us = 200000u;   /* 200 ms */

    bool alive = link_m_send_ctrl(&g_session, LINK_OP_HELLO, 0, 0, NULL, 0) &&
                 link_m_recv_ctrl(&g_session) &&
                 ((const link_hdr_t *)g_ctrl_rx)->op == LINK_OP_HELLO_ACK;

    g_session.handshake_timeout_us = 0;   /* back to the default */

    if (alive) {
        fails = 0;
        backoff = 0;
        return true;
    }

    /* Escalate rather than reaching for the biggest hammer immediately.
     * The three mechanisms recover different failures and none of them
     * subsumes the others:
     *
     *   do nothing   a slave that is merely still booting, or absent
     *   FS request   a slave whose foreground is stuck — its timer
     *                interrupt still runs, so it can reboot itself
     *   reset pulse  a slave in lockup with interrupts off, which no
     *                amount of software on either side can reach
     *
     * The slave's own 8 s watchdog runs underneath all of this. */
    fails++;

    /* Back off after asking for a reset. The slave needs a moment to
     * boot and run its self-test, and probing again before it is ready
     * just resets it a second time — at the wrong interval that becomes
     * a reboot loop the operator sees as "the slave never comes up". */
    if (backoff) {
        backoff--;
        return false;
    }

    if ((fails % 2) == 0) {
        link_m_request_slave_reset(&g_session);
        backoff = RECONNECT_BACKOFF_TICKS;
    }

    /* The bottom rung, and it needs a longer backoff than the one above
     * it. An FS reboot goes through the watchdog, so the slave knows it
     * was asked and skips its console-attach window; a RUN pulse is a
     * cold start and it cannot know, so it waits out the whole window
     * before it serves anything. Re-probing on the FS schedule would
     * reset it again while it was still counting, which is the reboot
     * loop the slave's own boot comment warns about — seen from the
     * other end. */
    if (run_available() && (fails % 4) == 0) {
        slave_reset_pulse();
        backoff = RECONNECT_BACKOFF_TICKS_COLD;
    }

    return false;
}

/* Short-timeout HELLO, used by the reconnect probe and the reset test. */
static bool slave_answers(void) {
    g_session.handshake_timeout_us = 200000u;   /* 200 ms */
    bool alive = link_m_send_ctrl(&g_session, LINK_OP_HELLO, 0, 0, NULL, 0) &&
                 link_m_recv_ctrl(&g_session) &&
                 ((const link_hdr_t *)g_ctrl_rx)->op == LINK_OP_HELLO_ACK;
    g_session.handshake_timeout_us = 0;
    return alive;
}

bool diag_link_reset_slave(void) {
    if (!slave_answers()) {
        link_log("reset: slave not answering to begin with");
        return false;
    }
    link_log("reset: slave alive, pulsing FS for %u ms...",
                (unsigned)LINK_RESET_PULSE_MS);

    link_m_request_slave_reset(&g_session);

    /* It has to actually stop answering, or we have proved nothing. */
    bool went_away = false;
    for (int i = 0; i < 30 && !went_away; i++) {
        if (!slave_answers()) went_away = true;
        else sleep_ms(50);
    }
    if (!went_away) {
        link_log("reset: slave never stopped answering - FS ignored");
        return false;
    }
    link_log("reset: slave went down");

    /* Back within a few seconds: it skips its console-attach window
     * after a watchdog reboot but still reruns its whole self-test. */
    absolute_time_t t0 = get_absolute_time();
    for (int i = 0; i < 100; i++) {
        if (slave_answers()) {
            int64_t ms = absolute_time_diff_us(t0, get_absolute_time()) / 1000;
            link_log("reset: slave back after %u ms", (unsigned)ms);
            return true;
        }
        sleep_ms(100);
    }
    link_log("reset: slave did not come back");
    return false;
}

/* How long to hold RUN low before believing the slave has gone quiet.
 *
 * Sized by the probe rather than by the part: an RP2350 is in reset
 * within microseconds of RUN going low, but proving it stopped answering
 * means asking, and slave_answers() spends up to 200 ms on the doorbell.
 * Two probes inside the hold, so a single unlucky timeout cannot pass
 * for a slave that is actually still running. */
#define HARD_RESET_PROBES 2

/* And how long to wait for it afterwards.
 *
 * Much longer than the FS path's ten seconds, because this is a cold
 * boot: watchdog_caused_reboot() is false, so the slave takes the branch
 * it skips on an FS reboot — up to 3 s waiting for USB CDC, then 100 ms,
 * then eight 250 ms attach-window steps — and only then brings the link
 * up and runs its self-test. Call it seven seconds of boot before it can
 * answer anything, and fifteen leaves room for a slower build without
 * being long enough that a genuinely dead slave holds the run up. */
#define HARD_RESET_RETURN_MS 15000u

diag_reset_t diag_link_hard_reset_slave(void) {
    if (!run_available()) return DIAG_RESET_NO_PIN;

    if (!slave_answers()) {
        link_log("hard reset: slave not answering to begin with");
        return DIAG_RESET_ABSENT;
    }

    link_log("hard reset: slave alive, holding %s low...", run_name());
    slave_reset_assert();

    /* The part that the FS test cannot do: ask while the pin is held.
     * An answer here is not a slow reset, it is a pin that does not
     * arrive — the slave is running normally because nothing reached
     * its RUN.
     *
     * Every probe has to answer before that accusation is made, not just
     * one. A slave held in reset leaves the whole bus high-impedance,
     * and the master is then reading floating pins: the odds of noise
     * decoding as a well-formed HELLO_ACK are small but they are not
     * zero, and the cost of getting it wrong is telling somebody their
     * board has an open net when it does not. One silence is proof it
     * went quiet; it takes unbroken answers to prove it never did. */
    unsigned answered = 0;
    for (int i = 0; i < HARD_RESET_PROBES; i++)
        if (slave_answers()) answered++;

    if (answered == HARD_RESET_PROBES) {
        slave_reset_release();
        link_log("hard reset: answered with %s held low - "
                 "the net does not reach the slave", run_name());
        return DIAG_RESET_HELD_ALIVE;
    }

    link_log("hard reset: quiet while held; releasing");
    slave_reset_release();

    absolute_time_t t0 = get_absolute_time();
    const absolute_time_t deadline = make_timeout_time_ms(HARD_RESET_RETURN_MS);
    while (absolute_time_diff_us(get_absolute_time(), deadline) > 0) {
        if (slave_answers()) {
            int64_t ms = absolute_time_diff_us(t0, get_absolute_time()) / 1000;
            link_log("hard reset: slave back after %u ms", (unsigned)ms);
            return DIAG_RESET_OK;
        }
        sleep_ms(100);
    }

    link_log("hard reset: slave did not come back");
    return DIAG_RESET_NO_RETURN;
}

/* diag_link_render() is gone: the registry owns the display. */
