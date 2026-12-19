/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * tests_audio.c — I2S, PWM and TurboSound.
 *
 *
 * WHY THESE ARE NOT TESTS
 *
 * They were, and it was dishonest. There is no loopback and no ADC
 * anywhere in the fleet, so past the pins nothing is measurable:
 *
 *   I2S         the PIO FIFO draining proves SCLK and LRCK are clocking.
 *               It says nothing about the TDA1387 converting, the analogue
 *               path, or whether the DAC is fitted at all.
 *   PWM         the slice counter advancing proves the peripheral runs.
 *               Same caveat past the pin.
 *   TurboSound  the 74HC595 chain is write-only — there is no path back
 *               from the AY — so this can drive it and nothing more.
 *
 * On megafrank all three also share GP9-GP11 behind a 74HC4052 the
 * firmware cannot select, so which one is audible depends on two switches
 * on the board. A PASS in a results list, arrived at without hearing
 * anything, is a claim the firmware is in no position to make — and it
 * ran once and stopped, which is precisely wrong for something whose
 * whole purpose is to be listened to with the switches in three
 * positions.
 *
 * So the rows are gone and what remains is a driver: play one melody
 * through one channel, tell me if the hardware stalled, and let the
 * interface loop it for as long as the operator wants. See frank_audio.h.
 *
 *
 * THE MELODY
 *
 * Metallica, "Enter Sandman" — the opening figure, transposed up so it
 * survives a square wave and a small speaker.
 *
 * It is built on E and the flat fifth above it, which is what makes it
 * useful here as well as recognisable: a tritone is unmistakable, so a
 * channel running at the wrong rate or dropping notes gives itself away
 * by ear without anyone needing to know the tune. A single tone would
 * not: a stuck LRCK, a dead channel and a working one all sound alike.
 */

#include "attest.h"
#include "frank_audio.h"
#include "registry.h"

#include "pcm5122.h"
#include "tlv320.h"
#include "es8311/es8311.h"

#include "audio_i2s.pio.h"
#include "hardware/clocks.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

#define SAMPLE_RATE 44100u

typedef struct { uint16_t hz; uint16_t ms; } note_t;

#define NOTE_E4  330
#define NOTE_G4  392
#define NOTE_Bb4 466
#define NOTE_B4  494
#define REST     0

static const note_t melody[] = {
    { NOTE_E4, 150 }, { NOTE_E4, 150 }, { NOTE_G4, 150 }, { NOTE_E4, 150 },
    { NOTE_Bb4,150 }, { REST,     60 },
    { NOTE_E4, 150 }, { NOTE_E4, 150 }, { NOTE_G4, 150 }, { NOTE_E4, 150 },
    { NOTE_B4, 300 }, { REST,    120 },
};
#define MELODY_LEN (sizeof(melody) / sizeof(melody[0]))

/* Which speaker each pass drives. Named rather than numbered because the
 * name is what goes on screen while it plays: three tones after the fact
 * leaves the operator working out which one they just heard. */
static const struct { const char *label; bool left, right; } channels[] = {
    { "Left",   true,  false },
    { "Right",  false, true  },
    { "Centre", true,  true  },
};

/* Does this board have PWM pins of its own, and only one of them? One
 * pin is one channel. No board in the table is shaped like that now -
 * xt8086 was, and grew a right channel - but a board with `pwm_l` and
 * nothing beside it should still get one pass called Mono rather than
 * three that all sound the same. */
static bool pwm_is_mono(const detect_result_t *d) {
    return d && d->board && d->board->pins.pwm_l != PIN_NC &&
           d->board->pins.pwm_r == PIN_NC;
}

/* One pass, not three, for the codec's Class-D amp — see frank_audio.h.
 * Everything else in the fleet is stereo from the pin outwards, except
 * PWM on a board with a single PWM pin. */
int audio_src_passes(const detect_result_t *d, audio_src_t s) {
    if (s == AUDIO_SRC_TLV320_SPK || s == AUDIO_SRC_ES8311) return 1;
    if (s == AUDIO_SRC_PWM && pwm_is_mono(d)) return 1;
    return AUDIO_CHANNELS;
}

const char *audio_channel_name(const detect_result_t *d, audio_src_t s, int ch) {
    /* "Left" would be true of the mono pass — the Class-D amp does take
     * the left mixer — and it would still be the wrong thing to put on
     * screen in the largest type the interface has, because the operator
     * reading it goes looking for the right one. */
    if (audio_src_passes(d, s) == 1) return "Mono";
    if (ch < 0 || ch >= AUDIO_CHANNELS) return "?";
    return channels[ch].label;
}

const char *audio_src_name(audio_src_t s) {
    switch (s) {
        case AUDIO_SRC_PWM: return "PWM";
        case AUDIO_SRC_I2S: return "TDA (I2S)";
        case AUDIO_SRC_TS:  return "TurboSound";
        case AUDIO_SRC_PCM5122: return "PCM5122";
        case AUDIO_SRC_TLV320_HP:  return "TLV320 phones";
        case AUDIO_SRC_TLV320_SPK: return "TLV320 speaker";
        case AUDIO_SRC_ES8311:     return "ES8311 codec";
        case AUDIO_SRC_I2S_TDA1545A: return "TDA1545A (I2S)";
        default:            return "?";
    }
}

frank_caps_t audio_src_cap(audio_src_t s) {
    switch (s) {
        /* Either way of reaching PWM will do, and audio_src_available()
         * tests for any bit rather than all of them. CAP_AUDIO_MUX is
         * megafrank's 74HC4052, whose fourth input is a pair of PWM pins;
         * CAP_AUDIO_PWM is a board with no mux and PWM pins of its own.
         * Gating on the mux alone was fine while it was the only route
         * and would have hidden xt8086's only output. */
        case AUDIO_SRC_PWM: return CAP_AUDIO_MUX | CAP_AUDIO_PWM;
        case AUDIO_SRC_I2S: return CAP_AUDIO_I2S;
        case AUDIO_SRC_I2S_TDA1545A: return CAP_AUDIO_TDA1545A;
        case AUDIO_SRC_TS:  return CAP_TURBOSOUND;
        case AUDIO_SRC_PCM5122: return CAP_AUDIO_PCM5122;
        /* Both outputs live behind the one capability: the codec is
         * soldered down, so a board that has it has both. */
        case AUDIO_SRC_TLV320_HP:
        case AUDIO_SRC_TLV320_SPK: return CAP_AUDIO_CODEC_I2C;
        case AUDIO_SRC_ES8311:     return CAP_AUDIO_ES8311;
        default:            return 0;
    }
}

bool audio_src_available(const detect_result_t *d, audio_src_t s) {
    if (!d || !d->board || d->board->id == FRANK_BOARD_UNKNOWN) return false;
    return (d->board->caps & audio_src_cap(s)) != 0;
}

/* The mux is the whole reason this exists.
 *
 * megafrank's 74HC4052 is a 4:1 selector driven by two switches, not two
 * enables — turning both on selects ground, which is silence, and looks
 * exactly like a dead amplifier. Any board that has the mux gets told
 * which way to set it; boards whose audio is hard-wired get nothing,
 * because inventing switches they do not have is worse than saying
 * nothing at all.
 *
 * The speaker's line is here rather than in the dialog because it is the
 * same kind of fact as the mux positions: something about the routing
 * that decides what the operator is about to hear, and that they cannot
 * see from the front of the board. */
const char *audio_src_hint(const detect_result_t *d, audio_src_t s) {
    if (s == AUDIO_SRC_TLV320_SPK)
        return "Mono: the Class-D amp takes the left channel";
    if (s == AUDIO_SRC_ES8311)
        return "Mono codec: jack (both sides) and speakers";

    /* Not a mux position, but the same kind of fact: where xt8086's PWM
     * ends up past the jack is a DIP switch, and an operator listening to
     * the monitor with S2-1 open hears nothing and has no way to see why.
     *
     * The speaker gets left and right summed, so on that board only the
     * jack can say which side a pass came out of. The manual note says
     * so; there is no room for it here. */
    if (s == AUDIO_SRC_PWM && d && d->board &&
        (d->board->caps & CAP_AUDIO_PWM))
        return "Jack always on. S2-1/2: HDMI L/R. S2-3: speaker";

    if (!d || !d->board || !(d->board->caps & CAP_AUDIO_MUX)) return NULL;
    switch (s) {
        case AUDIO_SRC_PWM: return "Audio mux: S1-1 off, S1-2 off";
        case AUDIO_SRC_I2S: return "Audio mux: S1-1 on,  S1-2 off";
        case AUDIO_SRC_TS:  return "Audio mux: S1-1 off, S1-2 on";
        default:            return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* I2S                                                                 */
/* ------------------------------------------------------------------ */

/* pio0 belongs to the inter-processor link and pio2 to the NES pads, so
 * I2S lives on pio1.
 *
 * Driven straight from the FIFO with no DMA and no interrupt, which is
 * not laziness: audio.c's i2s_init() installs an *exclusive* DMA_IRQ_0
 * handler, and the HSTX video driver has already taken DMA_IRQ_0. The
 * second irq_set_exclusive_handler() hard-asserts, panic() executes a
 * breakpoint with no debugger attached, and the core escalates into
 * lockup — report half-drawn, no message, no way back into BOOTSEL. A
 * tone needs neither DMA nor an interrupt, so it takes neither. */
static PIO  s_pio;
static uint s_sm;
static bool s_i2s_up;

/* Re-assert the pads and restart the state machine.
 *
 * Called at the top of every pass, not just the first. The TurboSound
 * path takes GP9/10/11 outright on the boards that have one, and the
 * GPIO short scan drives them as ordinary pins. Both hand the pads back,
 * but the state machine has been feeding a dead pin in the meantime and
 * its FIFO is full, so the next run pushed samples into a queue that
 * never drained and played nothing.
 *
 * That was the "sound only plays once" bug: the first run set everything
 * up and worked, every run after it was silent. */
static void i2s_reassert(uint data, uint clk_base) {
    const uint pins[] = { data, clk_base, clk_base + 1 };

    pio_sm_set_enabled(s_pio, s_sm, false);
    pio_sm_clear_fifos(s_pio, s_sm);

    for (unsigned i = 0; i < count_of(pins); i++) {
        pio_gpio_init(s_pio, pins[i]);
        gpio_set_drive_strength(pins[i], GPIO_DRIVE_STRENGTH_12MA);
    }

    pio_sm_restart(s_pio, s_sm);
    pio_sm_set_enabled(s_pio, s_sm, true);
}

/* Which pair the state machine is currently driving.
 *
 * There are two on a board carrying the audio hat - the onboard pins and
 * the hat's, which are different pins entirely - and one state machine
 * between them. Re-asserting the pads is enough when the pair has not
 * changed and is exactly wrong when it has: the program would keep
 * clocking the pins it was configured with while the caller believed it
 * had switched, which is silence with nothing to explain it. */
static int s_up_data = -1, s_up_clk = -1;
static bool s_up_swapped;
static uint32_t s_up_div;

/* The frame rate the state machine actually runs at: SAMPLE_RATE, give or
 * take the fractional divider, except where a codec's master clock sets it
 * (es8311_pass: 256 fs from an integer divider of clk_sys). */
static uint32_t s_rate = SAMPLE_RATE;

/* clk_swapped: LRCK on clk_pin and BCLK above it (board_desc.h
 * i2s_clk_swapped). div_8_8: the PIO divider in 8.8 fixed point, 0 for
 * SAMPLE_RATE's. */
static bool i2s_bring_up_on(int data_pin, int clk_pin, bool clk_swapped, uint32_t div_8_8) {
    if (data_pin == PIN_NC || clk_pin == PIN_NC) return false;

    const uint data = (uint)data_pin, clk_base = (uint)clk_pin;
    if (!div_8_8) div_8_8 = clock_get_hz(clk_sys) * 4u / SAMPLE_RATE;

    if (s_i2s_up && s_up_data == data_pin && s_up_clk == clk_pin &&
        s_up_swapped == clk_swapped && s_up_div == div_8_8) {
        i2s_reassert(data, clk_base);
        return true;
    }

    static bool s_claimed;
    static uint s_off, s_off_swapped;
    static bool s_have_swapped;
    if (!s_claimed) {
        s_pio = pio1;
        int sm = pio_claim_unused_sm(s_pio, false);
        if (sm < 0) return false;
        s_sm  = (uint)sm;
        s_off = pio_add_program(s_pio, &audio_i2s_program);
        s_claimed = true;
    }
    /* The swapped program only on the board that needs it, once. */
    if (clk_swapped && !s_have_swapped) {
        if (!pio_can_add_program(s_pio, &audio_i2s_clk_swapped_program)) return false;
        s_off_swapped = pio_add_program(s_pio, &audio_i2s_clk_swapped_program);
        s_have_swapped = true;
    }

    /* Route the pads to the PIO.
     *
     * audio_i2s_program_init() configures the state machine but does NOT
     * call pio_gpio_init() — the frank-msx driver did that separately
     * inside i2s_init(). Dropping these calls is why, once, the FIFO
     * drained happily, the probe reported ok, and absolutely nothing
     * reached the DAC: the pads never left SIO mode. */
    const uint pins[] = { data, clk_base, clk_base + 1 };
    for (unsigned i = 0; i < count_of(pins); i++) {
        pio_gpio_init(s_pio, pins[i]);
        gpio_set_drive_strength(pins[i], GPIO_DRIVE_STRENGTH_12MA);
    }

    /* The program only ever gets added once — re-adding it on every
     * source switch would exhaust the 32-instruction store after a
     * handful of trips through the Audio menu. */
    if (clk_swapped)
        audio_i2s_clk_swapped_program_init(s_pio, s_sm, s_off_swapped, data, clk_base);
    else
        audio_i2s_program_init(s_pio, s_sm, s_off, data, clk_base);

    /* 32 bits per stereo frame x 2 PIO cycles per bit, in 8.8 fixed
     * point — the same arithmetic the driver does. */
    pio_sm_set_clkdiv_int_frac(s_pio, s_sm, div_8_8 >> 8u, div_8_8 & 0xFFu);
    pio_sm_set_enabled(s_pio, s_sm, true);

    s_i2s_up     = true;
    s_up_data    = data_pin;
    s_up_clk     = clk_pin;
    s_up_swapped = clk_swapped;
    s_up_div     = div_8_8;
    s_rate       = (uint32_t)(((uint64_t)clock_get_hz(clk_sys) * 4u) / div_8_8);
    return true;
}

static bool i2s_bring_up(int data_pin, int clk_pin) {
    return i2s_bring_up_on(data_pin, clk_pin, false, 0);
}

/* How often the interface gets a look-in while a note is playing.
 *
 * 512 frames is 11.6 ms at 44.1 kHz, so the pointer updates about eighty
 * times a second instead of once per note. The tick has to be cheap:
 * the TX FIFO holds eight samples, 180 us, and anything slower than that
 * leaves the DAC holding its last level. Moving the cursor overlay is
 * microseconds — see ui_cursor.c — which is what makes this safe at all.
 * It was not, back when a pointer move meant recomposing the screen. */
#define I2S_TICK_FRAMES 512u

/* Returns false if the FIFO stops draining — which is the one thing this
 * path can actually detect: no bit clock — or if the tick asked to stop. */
static bool i2s_tone(uint32_t hz, bool left, bool right, uint32_t ms,
                     bool (*tick)(void)) {
    const uint32_t frames = (s_rate * ms) / 1000u;
    const uint32_t half   = s_rate / (2u * hz);
    const int16_t  amp    = 9000;            /* ~27% of full scale */

    absolute_time_t deadline = make_timeout_time_ms(ms * 4u + 200u);

    uint32_t to_tick = I2S_TICK_FRAMES;

    for (uint32_t i = 0; i < frames; i++) {
        if (tick && --to_tick == 0) {
            to_tick = I2S_TICK_FRAMES;
            if (tick()) return false;
        }

        int16_t v = ((i / half) & 1u) ? amp : (int16_t)-amp;

        /* Right in the high half, left in the low half — and not the
         * other way round, which is what this did and what made every
         * pass come out of the wrong speaker.
         *
         * The header in audio_i2s.pio says bits 31:16 are "sample ws=0"
         * and that is where the mistake came from. Trace the program
         * instead. The first sixteen bits shifted out are the high half,
         * and they leave during bitloop1, whose side-set holds WS high.
         * WS falls on the sixteenth of them, and I2S puts the MSB of a
         * word one bit clock *after* the WS edge that selects it — so
         * the transition bit still belongs to the word that was ending
         * and the left word is the sixteen bits after it. High half is
         * WS=1, which is right; low half is left.
         *
         * pico-extras, which this program comes from, agrees the long
         * way round: it DMAs interleaved int16 pairs with left at the
         * lower address, and a little-endian 32-bit read of [L, R] puts
         * R in the high half. */
        uint32_t w = ((uint32_t)(uint16_t)(right ? v : 0) << 16)
                   |  (uint32_t)(uint16_t)(left  ? v : 0);

        while (pio_sm_is_tx_fifo_full(s_pio, s_sm)) {
            if (absolute_time_diff_us(get_absolute_time(), deadline) < 0)
                return false;
        }
        pio_sm_put(s_pio, s_sm, w);
    }
    return true;
}

/* `swap_lr` is the DAC's, not the protocol's — see CAP_AUDIO_TDA1545A in
 * frank_caps.h. The two labels are exchanged here rather than in
 * i2s_tone(), whose packing is correct for I2S and whose comment above
 * explains at length how the halves were established; a DAC that reads
 * the frame the other way round is a fact about the DAC, and this is the
 * one line where saying so does not put that reasoning back in doubt. */
static bool i2s_melody(int ch, bool swap_lr, bool (*abort_fn)(void));

static bool i2s_pass_on(int data_pin, int clk_pin, int ch, bool swap_lr,
                        bool (*abort_fn)(void)) {
    if (!i2s_bring_up(data_pin, clk_pin)) return false;
    return i2s_melody(ch, swap_lr, abort_fn);
}

/* The melody on whatever I2S is up, channel ch of channels[]. */
static bool i2s_melody(int ch, bool swap_lr, bool (*abort_fn)(void)) {

    const bool want_l = swap_lr ? channels[ch].right : channels[ch].left;
    const bool want_r = swap_lr ? channels[ch].left  : channels[ch].right;

    for (unsigned n = 0; n < MELODY_LEN; n++) {
        if (abort_fn && abort_fn()) return false;

        if (melody[n].hz == REST) {
            /* A rest still has to be clocked out as samples. Letting the
             * FIFO run dry leaves the DAC holding its last level, which
             * clicks — and on a genuinely stuck channel would look like
             * silence for the wrong reason. */
            if (!i2s_tone(1, false, false, melody[n].ms, abort_fn)) return false;
        } else if (!i2s_tone(melody[n].hz, want_l, want_r,
                             melody[n].ms, abort_fn)) {
            return false;
        }
    }
    return true;
}

/* The hat: configure the DAC over I2C, then play the same melody out of
 * the pins it listens on.
 *
 * The I2C setup is the whole difference between this and the I2S source
 * above. The DAC comes out of reset muted and in standby, waiting for a
 * master clock the hat does not wire, so without it the state machine
 * clocks a perfectly good signal into a part that is not listening -
 * which is silence with every pin doing exactly what it should.
 *
 * Reconfigured on every pass rather than once. The hat can be plugged in
 * while this dialog is looping, which is a reasonable thing for an
 * operator to try, and it costs nine register writes. */
/* frank_next's codec.
 *
 * Same shape as pcm_pass() and the same caveat: the codec is configured
 * before the bit clock exists, so its PLL locks when the I2S state
 * machine starts rather than while it is being told to. The PCM5122
 * path does the same and works. If a FRANK Next is silent here with
 * every write acknowledged, that ordering is the first thing to try
 * inverting - see tlv320.h.
 *
 * Unlike the hat, this codec is on the board's own I2S pins.
 *
 * `out` picks which of the codec's two output blocks is powered for this
 * pass, and the other stays down — see tlv320.h. Re-running the whole
 * init on every pass is what makes switching between them from the menu
 * work at all: the sequence opens with a software reset, so the block
 * that was live is off before the new one comes up. */
static bool tlv_pass(const frank_pins_t *pins, tlv320_out_t out, int ch,
                     bool (*abort_fn)(void)) {
    if (pins->i2c_sda == PIN_NC || pins->i2c_scl == PIN_NC) return false;
    if (!tlv320_init((unsigned)pins->i2c_sda, (unsigned)pins->i2c_scl, out))
        return false;

    /* Never swapped: the flag describes the soldered TDA, and this is a
     * TLV320 taking ordinary I2S. */
    return i2s_pass_on(pins->i2s_data, pins->i2s_clk_base, ch, false, abort_fn);
}

/* The Olimex RP2350pc's ES8311 (es8311.h).
 *
 * The codec needs a master clock at 256 fs, locked to LRCK. GPOUT on the
 * MCLK pin divides clk_sys by an integer, and the state machine's divider is
 * four times the same integer (64 PIO cycles a frame against 256 MCLK
 * cycles), so the two cannot drift apart. The price is the frame rate:
 * 252 MHz / 22 / 256 = 44.74 kHz rather than 44.1, the melody 1.5% sharp.
 *
 * Mono: one DAC, so one pass, the same samples in both halves of the frame
 * whichever the DAC listens to. */
static bool es8311_pass(const frank_pins_t *pins, bool clk_swapped, bool (*abort_fn)(void)) {
    if (pins->i2c_sda == PIN_NC || pins->i2c_scl == PIN_NC ||
        pins->i2s_mclk == PIN_NC) return false;

    const uint32_t sys = clock_get_hz(clk_sys);
    const uint32_t mdiv = (sys + 256u * SAMPLE_RATE / 2u) / (256u * SAMPLE_RATE);
    clock_gpio_init((uint)pins->i2s_mclk, CLOCKS_CLK_GPOUT0_CTRL_AUXSRC_VALUE_CLK_SYS, (float)mdiv);

    if (!i2s_bring_up_on(pins->i2s_data, pins->i2s_clk_base, clk_swapped, (mdiv * 4u) << 8u))
        return false;
    /* the bit clock running before the codec is told what it is getting */
    if (!es8311_init((unsigned)pins->i2c_sda, (unsigned)pins->i2c_scl)) return false;

    return i2s_melody(2 /* both halves */, false, abort_fn);
}

static bool pcm_pass(const frank_pins_t *pins, int ch, bool (*abort_fn)(void)) {
    if (pins->i2c_sda == PIN_NC || pins->i2c_scl == PIN_NC) return false;
    if (!pcm5122_init((unsigned)pins->i2c_sda, (unsigned)pins->i2c_scl))
        return false;

    /* Likewise: the hat's DAC is a PCM5122 whatever the board it is
     * plugged into has soldered down. */
    return i2s_pass_on(pins->pcm_i2s_data, pins->pcm_i2s_clk_base, ch,
                       false, abort_fn);
}

/* Sleep, but let the interface breathe.
 *
 * Used by the paths that genuinely idle — a rest, and every note of the
 * TurboSound melody, where the AYs generate the tone themselves and the
 * CPU has nothing to do. A single sleep_ms() of 300 there froze the
 * pointer for the whole note for no reason at all.
 *
 * Returns false if the tick asked to stop. */
static bool quiet_wait(uint32_t ms, bool (*tick)(void)) {
    while (ms) {
        const uint32_t slice = ms > 8u ? 8u : ms;
        sleep_ms(slice);
        ms -= slice;
        if (tick && tick()) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* PWM                                                                 */
/* ------------------------------------------------------------------ */

/* The same two pins as I2S, through RC filters, with the 74HC4052
 * choosing which analogue path reaches the amplifier.
 *
 * The clock pin is left and the data pin is right. Nothing in the pin
 * names says so — these are the I2S pins wearing another hat, and which
 * RC filter reaches which side of the mux is a board fact rather than a
 * protocol one. It was assigned the obvious way round, data first, and
 * that was wrong: heard on the bench with the passes coming out of the
 * opposite speaker to the one named. */
/* Which two pins this board's PWM comes out of.
 *
 * On the mux boards, the pair the 74HC4052's fourth input watches, which
 * are the I2S pins wearing a different function. On a board with PWM
 * pins of its own, those - and on one with only a left pin, that pin
 * twice: the melody loop below drives left and right separately and a
 * mono board makes only the one pass, so pointing both at the same pad is
 * what makes the same loop serve both shapes without a second copy of
 * it.
 *
 * xt8086's two land on different slices (GP46 is slice 11, GP44 slice
 * 10), which pwm_pass() already allows for. */
static bool pwm_pins(const frank_pins_t *pins, uint *left, uint *right) {
    if (pins->pwm_l != PIN_NC) {
        *left  = (uint)pins->pwm_l;
        *right = (uint)(pins->pwm_r != PIN_NC ? pins->pwm_r : pins->pwm_l);
        return true;
    }
    if (pins->i2s_data == PIN_NC || pins->i2s_clk_base == PIN_NC) return false;
    *left  = (uint)pins->i2s_clk_base;
    *right = (uint)pins->i2s_data;
    return true;
}

static bool pwm_pass(const frank_pins_t *pins, int ch, bool (*abort_fn)(void)) {
    uint pin_l, pin_r;
    if (!pwm_pins(pins, &pin_l, &pin_r)) return false;

    gpio_set_function(pin_l, GPIO_FUNC_PWM);
    gpio_set_function(pin_r, GPIO_FUNC_PWM);

    const uint slice_l = pwm_gpio_to_slice_num(pin_l);
    const uint slice_r = pwm_gpio_to_slice_num(pin_r);

    pwm_config c = pwm_get_default_config();
    pwm_config_set_clkdiv(&c, 1.0f);
    pwm_config_set_wrap(&c, 1023);
    pwm_init(slice_l, &c, true);
    if (slice_r != slice_l) pwm_init(slice_r, &c, true);

    /* The counter advancing is the only measurable part: it proves the
     * slice is clocked. Everything past the pin is inaudible to the
     * firmware. */
    const uint16_t c0 = pwm_get_counter(slice_l);
    busy_wait_us_32(50);
    if (pwm_get_counter(slice_l) == c0) return false;

    /* The pads have changed owner; I2S must set itself up again. */
    s_i2s_up = false;

    /* Square wave by flipping the duty at the note frequency; the RC
     * filter on the way to the mux does the smoothing. */
    for (unsigned n = 0; n < MELODY_LEN; n++) {
        if (abort_fn && abort_fn()) return false;

        if (melody[n].hz == REST) {
            pwm_set_gpio_level(pin_l, 0);
            pwm_set_gpio_level(pin_r, 0);
            if (!quiet_wait(melody[n].ms, abort_fn)) return false;
            continue;
        }

        const uint32_t half_us = 500000u / melody[n].hz;
        const uint32_t cycles  = (melody[n].ms * 1000u) / (half_us * 2u);

        /* Roughly every 10 ms, whatever the pitch. This loop busy-waits
         * the whole note, so without a tick inside it the pointer would
         * only move once per note. */
        uint32_t per_tick = 10000u / (half_us * 2u);
        if (!per_tick) per_tick = 1u;

        for (uint32_t i = 0; i < cycles; i++) {
            if (abort_fn && (i % per_tick) == 0 && abort_fn()) return false;

            if (channels[ch].left)  pwm_set_gpio_level(pin_l, 900);
            if (channels[ch].right) pwm_set_gpio_level(pin_r, 900);
            busy_wait_us_32(half_us);
            if (channels[ch].left)  pwm_set_gpio_level(pin_l, 124);
            if (channels[ch].right) pwm_set_gpio_level(pin_r, 124);
            busy_wait_us_32(half_us);
        }
    }
    return true;
}

/* Both pins, so which one is which side does not arise here. On a mono
 * board they are the same pin and everything below is idempotent. */
static void pwm_quiet(const frank_pins_t *pins) {
    uint pin_l, pin_r;
    if (!pwm_pins(pins, &pin_l, &pin_r)) return;
    pwm_set_gpio_level(pin_l, 0);
    pwm_set_gpio_level(pin_r, 0);
    pwm_set_enabled(pwm_gpio_to_slice_num(pin_l), false);
    pwm_set_enabled(pwm_gpio_to_slice_num(pin_r), false);
}

/* ------------------------------------------------------------------ */
/* TurboSound                                                          */
/* ------------------------------------------------------------------ */

/* Two AY-3-8910 clones behind a pair of chained 74HC595s.
 *
 * The 16-bit word format is taken from aySoft.h in SpeccyP, by Constantin
 * (billgilbert7000), https://github.com/billgilbert7000/SpeccyP — which
 * drives the same arrangement:
 *
 *     * R * B 1 0 W A  d d d d d d d d
 *       ^   ^ ^^^ ^ ^  \--- data ---/
 *       |   | |   | +- A0    1 = latch a register number
 *       |   | |   +--- WR
 *       |   | +------- chip select, active low, one bit each
 *       |   +--------- BEEP
 *       +------------- RESET, active low
 *
 * Writing one AY register is two strobes: latch the address with A0 high,
 * then the value with A0 low, each released while holding the same chip
 * select and the same data byte.
 *
 * Bit-banged rather than driven from PIO. SpeccyP uses a state machine
 * because it is servicing an emulated Z80 in real time; a register write
 * here has no deadline, and all three PIOs are spoken for.
 *
 * The pin assignment is confirmed against SpeccyP's Murmulator 2 board
 * file, which MegaFRANK follows: CLK_LATCH_595_BASE_PIN=9 with the PIO
 * side-set driving base+1 (GP10) once per bit and base+0 (GP9) once per
 * word — so GP9 is RCLK and GP10 is SRCLK — and DATA_595_PIN=11.
 *
 * One M2 init step does *not* apply here: SpeccyP generates the AY master
 * clock from PWM on GP29. MegaFRANK has its own X1 3.58 MHz oscillator
 * divided by a 74HC74 to 1.75 MHz, and its GP29 is the RTC's I2C clock.
 *
 * Nothing comes back. The 595 chain is write-only and there is no return
 * path from the AY, so this proves the firmware drove the pins in the
 * right order and nothing more — which is exactly why it is a dialog the
 * operator listens to rather than a row that claims a pass. */

/* The BEEP bit idles HIGH. SpeccyP ORs its `beep595` into every word and
 * out_beep595(false) sets that bit — so a zero here does not mean "no
 * beeper", it means the beeper is held *on*, which puts a DC level into
 * the same summing network the AYs feed. */
#define AY_BEEP_OFF 0x1000u

#define AY_RES     (0x0300u | AY_BEEP_OFF)  /* reset asserted (R low)   */
#define AY_Z       (0x4C00u | AY_BEEP_OFF)  /* neither chip addressed   */

/* Per chip: strobe words, and an idle word that keeps *that* chip
 * selected with the bus inactive.
 *
 * The idle word matters more than it looks. Returning to AY_Z between
 * latching a register number and writing its value drives both chip
 * selects high, so the address is latched with one selection and the
 * data written with another. SpeccyP never does this — send595_0()
 * returns to AY0_Z and send595_1() to AY1_Z, each preserving its own
 * chip select and the data byte. Using the common idle instead is why
 * 260 register writes went out and nothing was heard. */
#define AY0_LATCH  (0x4B00u | AY_BEEP_OFF)  /* chip 0, BDIR+BC1: latch  */
#define AY0_WRITE  (0x4A00u | AY_BEEP_OFF)  /* chip 0, BDIR only: write */
#define AY0_IDLE   (0x4800u | AY_BEEP_OFF)  /* chip 0 held, bus idle    */
#define AY1_LATCH  (0x4700u | AY_BEEP_OFF)
#define AY1_WRITE  (0x4600u | AY_BEEP_OFF)
#define AY1_IDLE   (0x4400u | AY_BEEP_OFF)

static void ay_send(const frank_pins_t *p, uint16_t word) {
    /* MSB first: the control byte leads, so it ends up in the second
     * register of the chain and the data byte in the first. */
    for (int b = 15; b >= 0; b--) {
        gpio_put((uint)p->ay_ser, (word >> b) & 1u);
        gpio_put((uint)p->ay_srclk, 1);
        busy_wait_us_32(1);
        gpio_put((uint)p->ay_srclk, 0);
        busy_wait_us_32(1);
    }
    gpio_put((uint)p->ay_rclk, 1);      /* latch to the outputs */
    busy_wait_us_32(1);
    gpio_put((uint)p->ay_rclk, 0);
}

static void ay_write(const frank_pins_t *p, int chip, uint8_t reg, uint8_t val) {
    const uint16_t latch = chip ? AY1_LATCH : AY0_LATCH;
    const uint16_t write = chip ? AY1_WRITE : AY0_WRITE;
    const uint16_t idle  = chip ? AY1_IDLE  : AY0_IDLE;

    ay_send(p, latch | reg);
    ay_send(p, idle  | reg);      /* data byte held, not zeroed */
    ay_send(p, write | val);
    ay_send(p, idle  | val);
}

/* The AY divides its input clock by 16 for the tone counters. megafrank's
 * AYs run from the 74HC74 divider at 1.75 MHz — the Spectrum's rate,
 * which is what the chips and the music were designed around. */
#define AY_CLOCK_HZ 1750000u
#define AY_PERIOD(f) ((uint16_t)(AY_CLOCK_HZ / (16u * (f))))

/* Channel C is the left output, A the right, B the centre.
 *
 * ACB stereo, which is how a TurboSound board is normally wired, and the
 * pairing was written down the way it is normally *said* — A left, C
 * right — without anyone having listened to it. On the bench it is the
 * other way round. B in the middle is not in doubt: it is the channel
 * both sides get, so it sounds the same whichever way the outer two go,
 * which is exactly why this went unnoticed until someone tried the
 * outer two. */
static const uint8_t ay_chan_for[AUDIO_CHANNELS] = { 2, 0, 1 };

static bool ay_claim(const frank_pins_t *pins) {
    if (pins->ay_rclk == PIN_NC || pins->ay_srclk == PIN_NC ||
        pins->ay_ser == PIN_NC)
        return false;

    /* These are the I2S pins wearing another hat, so take them back. */
    s_i2s_up = false;
    const uint sig[3] = { (uint)pins->ay_rclk, (uint)pins->ay_srclk,
                          (uint)pins->ay_ser };
    for (int i = 0; i < 3; i++) {
        gpio_init(sig[i]);
        gpio_set_dir(sig[i], GPIO_OUT);
        gpio_put(sig[i], 0);
    }
    return true;
}

static bool ts_pass(const frank_pins_t *pins, int c, bool (*abort_fn)(void)) {
    if (!ay_claim(pins)) return false;

    ay_send(pins, AY_RES);
    sleep_ms(5);
    ay_send(pins, AY_Z);

    for (int chip = 0; chip < 2; chip++) {
        ay_write(pins, chip, 7, 0x38);                   /* tone A/B/C, no noise */
        for (int ch = 0; ch < 3; ch++)
            ay_write(pins, chip, (uint8_t)(8 + ch), 0);  /* start silent */
    }

    const uint8_t ch = ay_chan_for[c];

    for (unsigned n = 0; n < MELODY_LEN; n++) {
        if (abort_fn && abort_fn()) return false;

        if (melody[n].hz != REST) {
            const uint16_t per = AY_PERIOD(melody[n].hz);
            /* Both chips together: a TurboSound with one dead AY would
             * otherwise pass unnoticed on whichever half was picked. */
            for (int chip = 0; chip < 2; chip++) {
                ay_write(pins, chip, (uint8_t)(ch * 2),     per & 0xFF);
                ay_write(pins, chip, (uint8_t)(ch * 2 + 1), per >> 8);
                ay_write(pins, chip, (uint8_t)(8 + ch),     12);
            }
        }
        const bool go_on = quiet_wait(melody[n].ms, abort_fn);

        for (int chip = 0; chip < 2; chip++)
            ay_write(pins, chip, (uint8_t)(8 + ch), 0);
        if (!go_on) return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* The interface frank_audio.h publishes                               */
/* ------------------------------------------------------------------ */

bool audio_play(const detect_result_t *d, audio_src_t s, int ch,
                bool (*abort_fn)(void)) {
    if (!audio_src_available(d, s)) return false;
    if (ch < 0 || ch >= audio_src_passes(d, s)) return false;

    const frank_pins_t *pins = &d->board->pins;
    switch (s) {
        case AUDIO_SRC_I2S:
            return i2s_pass_on(pins->i2s_data, pins->i2s_clk_base, ch,
                               false, abort_fn);
        case AUDIO_SRC_I2S_TDA1545A:
            return i2s_pass_on(pins->i2s_data, pins->i2s_clk_base, ch,
                               true, abort_fn);
        case AUDIO_SRC_PWM: return pwm_pass(pins, ch, abort_fn);
        case AUDIO_SRC_TS:  return ts_pass(pins, ch, abort_fn);
        case AUDIO_SRC_PCM5122: return pcm_pass(pins, ch, abort_fn);
        case AUDIO_SRC_TLV320_HP:
            return tlv_pass(pins, TLV320_OUT_HP, ch, abort_fn);
        case AUDIO_SRC_TLV320_SPK:
            return tlv_pass(pins, TLV320_OUT_SPK, ch, abort_fn);
        case AUDIO_SRC_ES8311:
            return es8311_pass(pins, d->board->i2s_clk_swapped, abort_fn);
        default:            return false;
    }
}

void audio_ts_silence(const detect_result_t *d) {
    if (!d || !d->board) return;
    if (!(d->board->caps & CAP_TURBOSOUND)) return;

    const frank_pins_t *pins = &d->board->pins;
    if (!ay_claim(pins)) return;

    /* Reset first, then say it again in registers.
     *
     * The R bit clears the chip, but it is one line into a part that has
     * just been powered and whose reset behaviour is worth not relying
     * on alone. Writing the mixer off and all three volumes to zero
     * afterwards leaves nothing to argue about, on both chips, and is
     * what the audio dialog does before it starts a pass. */
    ay_send(pins, AY_RES);
    sleep_ms(5);
    ay_send(pins, AY_Z);

    for (int chip = 0; chip < 2; chip++) {
        ay_write(pins, chip, 7, 0x3F);                   /* everything off */
        for (int ch = 0; ch < 3; ch++)
            ay_write(pins, chip, (uint8_t)(8 + ch), 0);  /* and silent     */
    }
    ay_send(pins, AY_Z);
}

void audio_stop(const detect_result_t *d, audio_src_t s) {
    if (!d || !d->board) return;
    const frank_pins_t *pins = &d->board->pins;

    switch (s) {
        case AUDIO_SRC_I2S:
        case AUDIO_SRC_I2S_TDA1545A:
            if (s_i2s_up) {
                pio_sm_set_enabled(s_pio, s_sm, false);
                pio_sm_clear_fifos(s_pio, s_sm);
            }
            break;
        case AUDIO_SRC_PWM:
            pwm_quiet(pins);
            break;
        case AUDIO_SRC_PCM5122:
            /* Stop the clocks first, then mute the DAC. The other way
             * round leaves the part unmuted for as long as the I2C
             * writes take, holding whatever level the last sample had -
             * which is the click at the end of every pass. */
            if (s_i2s_up) {
                pio_sm_set_enabled(s_pio, s_sm, false);
                pio_sm_clear_fifos(s_pio, s_sm);
            }
            if (pins->i2c_sda != PIN_NC && pins->i2c_scl != PIN_NC)
                pcm5122_quiet((unsigned)pins->i2c_sda, (unsigned)pins->i2c_scl);
            break;
        case AUDIO_SRC_TLV320_HP:
        case AUDIO_SRC_TLV320_SPK:
            /* Clocks down first, then the codec, for the same reason
             * the PCM5122 case below spells out: a driver left live
             * with no bit clock holds the last sample's level, and that
             * is the click. tlv320_quiet() takes both output blocks
             * down, so the two sources share this. */
            if (s_i2s_up) {
                pio_sm_set_enabled(s_pio, s_sm, false);
                pio_sm_clear_fifos(s_pio, s_sm);
            }
            if (pins->i2c_sda != PIN_NC && pins->i2c_scl != PIN_NC)
                tlv320_quiet((unsigned)pins->i2c_sda, (unsigned)pins->i2c_scl);
            break;
        case AUDIO_SRC_ES8311:
            /* clocks down, then the codec muted, then the master clock off */
            if (s_i2s_up) {
                pio_sm_set_enabled(s_pio, s_sm, false);
                pio_sm_clear_fifos(s_pio, s_sm);
            }
            if (pins->i2c_sda != PIN_NC && pins->i2c_scl != PIN_NC)
                es8311_quiet((unsigned)pins->i2c_sda, (unsigned)pins->i2c_scl);
            if (pins->i2s_mclk != PIN_NC) gpio_deinit((uint)pins->i2s_mclk);
            break;
        case AUDIO_SRC_TS:
            if (ay_claim(pins)) {
                for (int chip = 0; chip < 2; chip++)
                    for (int ch = 0; ch < 3; ch++)
                        ay_write(pins, chip, (uint8_t)(8 + ch), 0);
                ay_send(pins, AY_Z);
            }
            break;
        default:
            break;
    }
}
