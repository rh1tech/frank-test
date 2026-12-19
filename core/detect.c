/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * detect.c — board identification.
 *
 * Ordering is deliberate: the cheapest and most certain evidence first,
 * so that by the time the fingerprint runs it is only being asked to
 * separate boards that everything else already agrees on.
 *
 *   Tier 0  silicon      free, touches nothing, splits the fleet in three
 *   Tier 1  active probes each answers yes for one or two boards only
 *   Tier 2  pin signature separates what is left
 *   Tier 3  declared     resolves what physics cannot
 *
 * Tier 1 is where the confidence comes from. A DS2401 answering with a
 * valid family byte and CRC is not an inference; a PSRAM responding on
 * CS 8 with a coherent size is not an inference. The fingerprint is the
 * weakest of the three and is treated accordingly — it breaks ties, it
 * does not make findings.
 */

#include "detect.h"
#include "i2c_bb.h"
#include "es8311/es8311.h"
#include "pinsig.h"
#include "mem_test.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/structs/sysinfo.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Tier 0 — silicon                                                    */
/* ------------------------------------------------------------------ */

static void tier0_silicon(detect_result_t *r) {
    uint32_t chip_id = *((io_ro_32 *)(SYSINFO_BASE + SYSINFO_CHIP_ID_OFFSET));
    r->chip_rev = (uint8_t)((chip_id >> 28) & 0xFu);

    /* PACKAGE_SEL bit 0: 1 = QFN-60 (A, 30 GPIOs), 0 = QFN-80 (B, 48).
     * The PGA2350 module carries a B die, so it lands here too. */
    uint32_t pkg = *((io_ro_32 *)(SYSINFO_BASE + SYSINFO_PACKAGE_SEL_OFFSET));
    r->mcu = (pkg & 1u) ? FRANK_MCU_RP2350A : FRANK_MCU_RP2350B;

    /* Takes the QMI out of XIP to issue a raw 0x9F, so it must run with
     * the other core parked — which at this point in boot it is. */
    mem_test_flash_identify(&r->flash_jedec, r->chip_id);
    r->flash_bytes = mem_test_flash_capacity(r->flash_jedec);
}

/* ------------------------------------------------------------------ */
/* Bit-banged I2C — see core/i2c_bb.c, which this used to own. The scan
 * and the RTC oscillator check needed register reads as well as an ack,
 * so it moved rather than being written twice.                        */
/* ------------------------------------------------------------------ */

/* Bit-banged 1-Wire (DS2401)                                          */
/* ------------------------------------------------------------------ */

/* Timings from the DS2401 datasheet's standard speed. They are written
 * as literals rather than derived, because 1-Wire's margins are in
 * microseconds and a "tidier" expression is how they get broken. */

static bool ow_reset(unsigned pin) {
    gpio_init(pin);
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_OUT);        /* pull the bus low       */
    busy_wait_us_32(480);
    gpio_set_dir(pin, GPIO_IN);         /* release; 4.7K pulls up */
    busy_wait_us_32(70);
    bool presence = !gpio_get(pin);     /* the part answers low   */
    busy_wait_us_32(410);
    return presence;
}

static void ow_write_bit(unsigned pin, bool bit) {
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_OUT);
    busy_wait_us_32(bit ? 6 : 60);
    gpio_set_dir(pin, GPIO_IN);
    busy_wait_us_32(bit ? 64 : 10);
}

static bool ow_read_bit(unsigned pin) {
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_OUT);
    busy_wait_us_32(6);
    gpio_set_dir(pin, GPIO_IN);
    busy_wait_us_32(9);
    bool b = gpio_get(pin);
    busy_wait_us_32(55);
    return b;
}

static void ow_write_byte(unsigned pin, uint8_t v) {
    for (int i = 0; i < 8; i++) ow_write_bit(pin, (v >> i) & 1u);
}

static uint8_t ow_read_byte(unsigned pin) {
    uint8_t v = 0;
    for (int i = 0; i < 8; i++) if (ow_read_bit(pin)) v |= (uint8_t)(1u << i);
    return v;
}

static uint8_t ow_crc8(const uint8_t *d, unsigned len) {
    uint8_t crc = 0;
    while (len--) {
        uint8_t b = *d++;
        for (int i = 0; i < 8; i++) {
            uint8_t mix = (uint8_t)((crc ^ b) & 1u);
            crc >>= 1;
            if (mix) crc ^= 0x8Cu;
            b >>= 1;
        }
    }
    return crc;
}

/* Read the 64-bit ROM. Returns true only when the family byte says
 * DS2401 (0x01) and the CRC checks — a presence pulse alone is too easy
 * to fake with a floating pin and a stray pull-up. */
static bool ds2401_read(unsigned pin, uint8_t rom[8]) {
    if (!ow_reset(pin)) return false;

    ow_write_byte(pin, 0x33);          /* READ ROM */
    for (int i = 0; i < 8; i++) rom[i] = ow_read_byte(pin);

    gpio_set_dir(pin, GPIO_IN);
    gpio_disable_pulls(pin);

    if (rom[0] != 0x01) return false;
    return ow_crc8(rom, 8) == 0;
}

/* ------------------------------------------------------------------ */
/* Tier 1 — active probes                                              */
/* ------------------------------------------------------------------ */

/* Every candidate chip-select in the fleet. The sweep is ordered so the
 * commonest comes first, but all of them are tried: a board that answers
 * on two would be a finding worth seeing, not something to short-circuit
 * past. */
static const uint8_t psram_cs_candidates[] = { 8, 47, 0 };

/* Attempts the I2C scan gets, and how long it waits between them. Six
 * tries at 40 ms covers a part that is slow out of its own reset without
 * making a genuinely empty bus cost a quarter of a second. */
#define I2C_SCAN_ATTEMPTS    6u
#define I2C_SCAN_BACKOFF_MS 40u

static void tier1_probes(detect_result_t *r,
                         const frank_board_desc_t **cands, unsigned n) {
    r->psram_cs_found = PIN_NC;
    r->onewire_pin    = PIN_NC;

    /* ---- PSRAM on the QMI ---- */
    for (unsigned i = 0; i < sizeof(psram_cs_candidates); i++) {
        unsigned cs = psram_cs_candidates[i];

        /* Only try chip selects some candidate actually uses. Probing a
         * pin that is a UART line on this board would drive it. */
        bool plausible = false;
        for (unsigned c = 0; c < n; c++)
            if (cands[c]->pins.psram_cs == (int8_t)cs) plausible = true;
        if (!plausible) continue;

        uint32_t bytes = mem_test_psram_probe(cs);
        if (bytes) {
            r->psram_cs_found = (int8_t)cs;
            r->psram_bytes    = bytes;
            break;
        }
    }

    /* ---- I2C: DS3231 at 0x68, TLV320DAC3100 at 0x18 ----
     *
     * Every candidate's bus, not just the first one's, and that used to
     * be a `break` on the assumption that "every candidate with I2C uses
     * GP28/29". xt8086 does not — its DS3231 is on GP38/39 — and with
     * the break in place its RTC never answered, which vetoed the board
     * out of its own identification.
     *
     * It stops at the first pair that *answers* rather than after the
     * first pair it tries, and that is a safety property rather than an
     * optimisation: bit-banging a bus onto pins that are something else
     * on this board drives them, and the sweep only continues past a
     * pair that had nothing on it — by which point the board owning that
     * pair is already ruled out by its own missing RTC.
     *
     * Four pairs exist in the table and none of them is idle on the
     * boards that do not use it. GP28/29 is megafrank's and frank_pga's,
     * and on frank_next it is the link's clock and valid for bus A.
     * GP2/GP3 is frank_next's, and on xt8086 it is the 8086's AD2 and
     * AD3. GP38/39 is xt8086's, and on frank_next it is bus B's clock
     * and valid. GP10/GP11 is frank_z0's, and it is tried last, because
     * its descriptor is last: elsewhere it is I2S clocks into a DAC or
     * the 8086's AD10 and AD11. Each board answers on its own pair
     * first, so in practice no board reaches another's — and where one would, the
     * pins it drives are the same ones tier 2's signature probe already
     * drives, on the same reasoning: an 8086 with no clock holds its bus
     * high-impedance, and a link line briefly clocked by an I2C probe
     * carries no framing the other half will act on. */
    for (unsigned c = 0; c < n; c++) {
        const frank_pins_t *p = &cands[c]->pins;
        if (p->i2c_sda == PIN_NC || p->i2c_scl == PIN_NC) continue;

        /* The same pair appears in several descriptors; probe it once. */
        bool seen = false;
        for (unsigned e = 0; e < c && !seen; e++)
            seen = cands[e]->pins.i2c_sda == p->i2c_sda &&
                   cands[e]->pins.i2c_scl == p->i2c_scl;
        if (seen) continue;

        const unsigned sda = (unsigned)p->i2c_sda, scl = (unsigned)p->i2c_scl;

        /* Scan, and try again if nothing answered.
         *
         * One attempt cannot tell a bus that is broken from a bus whose
         * parts have not finished their own power-on yet, or from one
         * left held by a slave that was interrupted mid-byte. Each
         * attempt begins with i2c_bb_init(), which clocks a stuck slave
         * off SDA before anything else happens, so the retry is a real
         * second chance rather than the same question asked twice.
         *
         * What it cannot fix is SCL: nothing on this bus stretches the
         * clock, so a clock line that stays low is not a slave to be
         * recovered, it is copper. That case is recorded rather than
         * retried into, and the report says so. */
        for (unsigned attempt = 1; attempt <= I2C_SCAN_ATTEMPTS; attempt++) {
            r->i2c_attempts = (uint8_t)attempt;
            i2c_bb_init(sda, scl);

            if (!i2c_bb_idle(sda, scl)) {
                r->i2c_sda_low = !gpio_get(sda);
                r->i2c_scl_low = !gpio_get(scl);
                i2c_bb_release(sda, scl);
                sleep_ms(I2C_SCAN_BACKOFF_MS);
                continue;
            }
            r->i2c_sda_low = r->i2c_scl_low = false;

            for (uint8_t a = 0x08u; a <= 0x77u; a++) {
                if (!i2c_bb_probe(sda, scl, a)) continue;
                if (r->i2c_addr_n < count_of(r->i2c_addr))
                    r->i2c_addr[r->i2c_addr_n++] = a;
                if (a == 0x68u) r->i2c_ds3231 = true;
                if (a == 0x51u) r->i2c_rv3032 = true;
                if (a == 0x18u) r->i2c_tlv320 = true;
                if (a == 0x20u) r->i2c_pcf8574 = true;
            }
            i2c_bb_release(sda, scl);

            /* 0x18 is the TLV320's address and the ES8311's (the Olimex
             * RP2350pc): the ES8311 says which it is in its chip ID. */
            if (r->i2c_tlv320 && es8311_identify(sda, scl)) {
                r->i2c_tlv320 = false;
                r->i2c_es8311 = true;
            }

            if (r->i2c_addr_n) break;
            sleep_ms(I2C_SCAN_BACKOFF_MS);
        }

        if (r->i2c_ds3231 || r->i2c_rv3032 || r->i2c_tlv320 || r->i2c_es8311) break;
    }

    /* ---- 1-Wire: GP30 on megafrank, which is now the only board
     * with a DS2401. The first FRANK Next had one on GP23 and the
     * second does not fit the part at all. ---- */
    for (unsigned c = 0; c < n && !r->onewire_found; c++) {
        int8_t pin = cands[c]->pins.onewire;
        if (pin == PIN_NC) continue;
        if (ds2401_read((unsigned)pin, r->onewire_rom)) {
            r->onewire_found = true;
            r->onewire_pin   = pin;
        }
    }

    /* ---- The inter-processor link ----
     *
     * Raise our doorbell and see whether the other half raises its own
     * inside 200 ms. Nothing here depends on the two chips agreeing
     * about absolute time, which is what makes it safe to run during
     * detection: the peer may still be booting, and a no-answer is a
     * legitimate result rather than a failure. */
    for (unsigned c = 0; c < n; c++) {
        const frank_pins_t *p = &cands[c]->pins;
        if (p->link_db_out == PIN_NC || p->link_db_in == PIN_NC) continue;

        gpio_init((unsigned)p->link_db_in);
        gpio_set_dir((unsigned)p->link_db_in, GPIO_IN);
        gpio_pull_down((unsigned)p->link_db_in);
        sleep_us(200);

        /* High before we ring is not an answer. A slave holds its
         * doorbell low until asked; a line that is already up is pulled
         * there by something else - FRANK PGA rev 2's GP42 is the RS232
         * CTS input behind a 4.7K pull-up - and counting it made a
         * single-processor board a linked one, which vetoed its own
         * descriptor and started the link on its ESP's TX pin. */
        if (gpio_get((unsigned)p->link_db_in)) {
            gpio_disable_pulls((unsigned)p->link_db_in);
            break;
        }

        gpio_init((unsigned)p->link_db_out);
        gpio_set_dir((unsigned)p->link_db_out, GPIO_OUT);
        gpio_put((unsigned)p->link_db_out, 1);

        absolute_time_t deadline = make_timeout_time_ms(200);
        while (absolute_time_diff_us(get_absolute_time(), deadline) > 0) {
            if (gpio_get((unsigned)p->link_db_in)) { r->link_peer = true; break; }
            sleep_us(200);
        }

        gpio_put((unsigned)p->link_db_out, 0);
        gpio_set_dir((unsigned)p->link_db_out, GPIO_IN);
        gpio_disable_pulls((unsigned)p->link_db_in);
        break;
    }
}

/* Does a candidate agree with what Tier 1 actually found?
 *
 * Returned as a veto rather than a score. These are positive
 * identifications: a board that claims a DS2401 when no DS2401 answered
 * is not "slightly less likely", it is wrong. Scoring them alongside
 * fuzzy pin states would let a good fingerprint outvote a hard fact. */
static bool tier1_consistent(const detect_result_t *r,
                             const frank_board_desc_t *d) {
    const frank_pins_t *p = &d->pins;

    bool wants_qmi_psram = (p->psram_cs != PIN_NC) && !(d->caps & CAP_PSRAM_SOFTSPI);
    if (wants_qmi_psram && r->psram_cs_found != p->psram_cs) return false;

    /* PSRAM that answered, on a board that declares none, normally rules
     * that board out — except on a socketed one, where the part may not
     * be the board's at all.
     *
     * A Pimoroni Pico Plus 2 carries 8 MB on GP47, which is inside the
     * module and never reaches the header. FRANK declares no PSRAM
     * because its carrier has none, so a Plus 2 in the socket vetoed
     * FRANK out of its own identification and left `core2` — RP2350B,
     * QMI PSRAM on GP47, and the only RP2350B descriptor still standing
     * once the rest had been vetoed on their own facts — to win by
     * being the last one there. A FRANK reported itself as a Core 2.
     *
     * Same reasoning as `flash_bytes = 0` meaning "lives on the module":
     * on a socketed board the module's memory is not a property of the
     * board, and its presence is evidence about neither.
     *
     * Keyed on module_memory rather than pico_socket, which is what this
     * first read and which is a narrower fact — "the header breaks out
     * GP0-22 and GP26-28" — that happens to be true of the one board the
     * exemption was written for. It is false of every PGA2350 carrier,
     * and a Pimoroni PGA2350 carries 8 MB on GP47 just as a Plus 2 does.
     * So on a real Oldskool the module's own PSRAM vetoed
     * oldskool, frank_pga and megafrank, and FRANK - the only board
     * exempt - won by being the last one standing, then opened HDMI on a
     * board jumpered for VGA. Measured on hardware, not inferred. */
    if (!wants_qmi_psram && !d->module_memory && r->psram_cs_found != PIN_NC &&
        !(d->caps & CAP_PSRAM_SOFTSPI)) return false;

    /* One way, like the DS2401 and the link peer below, and for exactly
     * the reasons given there. A part that answered proves the board has
     * it. A part that stayed quiet proves nothing: it may be a DNP
     * option, a dead part, an empty battery holder — or a bus that is
     * not working, which is the case that made this matter.
     *
     * This used to compare both ways, and on a FRANK Next with GP2 and
     * GP3 shorted to ground it did what the PSRAM comment above
     * describes in two other flavours: the RTC and the codec could not
     * answer, so the board was vetoed out of its own identification, and
     * `core2` won on 4 of 6 pins by being the last RP2350B descriptor
     * still standing. The board then reported itself as a Core 2, with
     * its own dead I2C bus as the reason.
     *
     * It was hidden until the bus fault was fixed in i2c_bb_probe(): a
     * stuck-low SDA acknowledges every address, so both parts came back
     * "present" and the two-way test passed by accident. Fixing the
     * false positive is what exposed this. */
    if (r->i2c_ds3231 && !(d->caps & CAP_RTC_DS3231))      return false;
    /* The same for the FRANK mini's RV-3032 on GP28/29: only the mini
     * declares it, so an answer at 0x51 rules out frank, whose signature
     * otherwise differs from the mini's in GP8 alone. */
    if (r->i2c_rv3032 && !(d->caps & CAP_RTC_RV3032))      return false;
    if (r->i2c_tlv320 && !(d->caps & CAP_AUDIO_CODEC_I2C)) return false;
    if (r->i2c_es8311 && !(d->caps & CAP_AUDIO_ES8311))    return false;
    /* FRANK Next rev B's expander: with the RV-3032 above, the evidence
     * that separates it from FRANK ZX, whose every signature pin agrees. */
    if (r->i2c_pcf8574 && !(d->caps & CAP_IO_PCF8574))     return false;

    /* A DS2401 that answered proves the board has one. A DS2401 that did
     * not answer proves nothing — the part is a DNP option on some
     * builds — so this veto only runs one way. */
    if (r->onewire_found && !(d->caps & CAP_ONEWIRE_DS2401)) return false;
    if (r->onewire_found && p->onewire != r->onewire_pin)    return false;

    /* Likewise: a peer that answered means this is a linked board. A
     * silent peer might just be a slave that has not booted yet. */
    if (r->link_peer && !(d->caps & CAP_LINK)) return false;

    return true;
}

/* ------------------------------------------------------------------ */
/* Tier 2 — fingerprint                                                */
/* ------------------------------------------------------------------ */

/* Rank by the *fraction* of a signature that matched, not the count.
 *
 * Counting absolute matches compares signatures of different lengths as
 * though they were the same evidence, and the failure is not academic:
 * on a core2 master, `zerofrank` matched 6 of its 7 pins and `core2` matched 6
 * of 6, which scored identically and produced a spurious three-way
 * ambiguity — with the wrong one first in the list. The pin it got wrong
 * was GP43, the 10K pull-up that is precisely what distinguishes them.
 *
 * A ratio makes a single mismatch decisive, which it should be: these
 * are not noisy measurements, they are pull-ups that either exist or do
 * not. Ties then break toward the longer signature, on the grounds that
 * more agreeing evidence beats less. */
static void tier2_fingerprint(detect_result_t *r,
                              const frank_board_desc_t **cands, unsigned n) {
    unsigned best = 0, second = 0;        /* permille */
    unsigned best_len = 0;
    const frank_board_desc_t *winner = NULL;

    for (unsigned i = 0; i < n; i++) {
        uint8_t  bad_pins[DETECT_MAX_MISMATCH];
        pinsig_t bad_got[DETECT_MAX_MISMATCH];
        unsigned bad = 0;
        unsigned matched = pinsig_score(cands[i], bad_pins, bad_got,
                                        DETECT_MAX_MISMATCH, &bad);
        unsigned len   = cands[i]->sig_len;
        unsigned score = len ? (matched * 1000u) / len : 0u;

        bool better = (score > best) ||
                      (score == best && len > best_len);

        if (better) {
            if (score > best) second = best;
            best     = score;
            best_len = len;
            winner   = cands[i];
            r->best_score      = matched;
            r->best_of         = len;
            r->mismatch_count  = bad < DETECT_MAX_MISMATCH ? bad : DETECT_MAX_MISMATCH;
            memcpy(r->mismatch, bad_pins, r->mismatch_count);
            memcpy(r->mismatch_got, bad_got,
                   r->mismatch_count * sizeof(bad_got[0]));
        } else if (score > second) {
            second = score;
        }
    }

    r->margin     = (int)best - (int)second;   /* permille */
    r->auto_guess = winner;

    /* Re-derive the candidate list as *the boards that tied for best*,
     * not everything Tier 1 failed to rule out.
     *
     * Those are different sets and the difference matters, because this
     * list is what the operator is asked to choose from. On a core2
     * master with the link peer briefly silent, the viable set included
     * the breakout — which the fingerprint had already ranked well below the
     * other two — and it appeared as option 1 in the dialog. Offering a
     * board the evidence has ruled out is a good way to have it picked. */
    r->candidate_count = 0;
    for (unsigned i = 0; i < n && r->candidate_count < DETECT_MAX_CANDIDATES; i++) {
        unsigned len = cands[i]->sig_len;
        if (!len) continue;
        uint8_t  scratch[DETECT_MAX_MISMATCH];
        unsigned bad = 0;
        unsigned matched = pinsig_score(cands[i], scratch, NULL,
                                        DETECT_MAX_MISMATCH, &bad);
        if ((matched * 1000u) / len == best)
            r->candidates[r->candidate_count++] = cands[i];
    }

    /* A zero margin means two descriptors explained the pins equally
     * well. Saying so is the correct output; picking the first is how a
     * detector produces a confident wrong answer. */
    r->ambiguous = (winner != NULL) && (r->margin == 0) && (n > 1);
}

/* ------------------------------------------------------------------ */
/* Driver                                                              */
/* ------------------------------------------------------------------ */

void detect_run(detect_result_t *out) {
    memset(out, 0, sizeof(*out));
    out->psram_cs_found = PIN_NC;
    out->onewire_pin    = PIN_NC;

    tier0_silicon(out);

    /* Everything this MCU class could be. */
    const frank_board_desc_t *all[DETECT_MAX_CANDIDATES * 4];
    unsigned n = frank_boards_for_mcu(out->mcu, all,
                                      sizeof(all) / sizeof(all[0]));

    tier1_probes(out, all, n);

    /* Keep only what Tier 1 did not rule out. */
    const frank_board_desc_t *viable[DETECT_MAX_CANDIDATES * 4];
    unsigned v = 0;
    for (unsigned i = 0; i < n; i++)
        if (tier1_consistent(out, all[i])) viable[v++] = all[i];

    /* If the vetoes eliminated everything, the board is something the
     * table does not describe, or a probe misfired. Fall back to the
     * unfiltered set so the fingerprint still has something to say —
     * a low-confidence guess plus a visible warning beats no output. */
    if (v == 0) {
        for (unsigned i = 0; i < n; i++) viable[v++] = all[i];
    }

    /* tier2_fingerprint() fills in the candidate list, from the boards
     * that tied rather than from everything viable. */
    tier2_fingerprint(out, viable, v);

    /* ---- Tier 3: declared identity wins, but never silently ---- */
#ifdef FRANK_BOARD_COMPILED
    frank_board_id_t compiled = frank_board_from_slug(FRANK_BOARD_COMPILED);
    if (compiled != FRANK_BOARD_UNKNOWN) {
        /* A slug names a board, not a half of one, and frank_board_desc()
         * wants an exact role. Asking for the fingerprint's role works
         * only when there was a fingerprint; with none — which is the
         * usual reason for forcing a board in the first place — it asked
         * for SINGLE, got NULL for every master/slave board, and fell
         * through to the fallback descriptor. The override appeared to
         * do nothing.
         *
         * So try the suggested role first and then the others, and take
         * only a descriptor this silicon could actually be running. */
        static const frank_role_t roles[] = {
            FRANK_ROLE_SINGLE, FRANK_ROLE_MASTER, FRANK_ROLE_SLAVE,
        };
        const frank_role_t first = out->auto_guess ? out->auto_guess->role
                                                   : FRANK_ROLE_SINGLE;
        const frank_board_desc_t *d = frank_board_desc(compiled, first);

        for (unsigned i = 0; !d && i < count_of(roles); i++) {
            const frank_board_desc_t *c = frank_board_desc(compiled, roles[i]);
            if (c && (c->mcu == out->mcu || c->mcu == FRANK_MCU_ANY)) d = c;
        }
        if (d) {
            out->board  = d;
            out->source = DETECT_SRC_COMPILED;
        }
    }
#endif

    /* No stored board.
     *
     * There was one, in a dedicated flash sector, so a board the
     * fingerprint could not place would be named once rather than once
     * per boot.
     * It is gone: a stored answer is invisible, outlives the operator
     * changing their mind, and travels with the firmware image rather
     * than with the board. A reset should start from what the hardware
     * says, and the operator overrides it from Board > Set Board for as
     * long as that session lasts. */

    if (!out->board && !out->ambiguous) {
        out->board  = out->auto_guess;
        out->source = out->board ? DETECT_SRC_AUTO : DETECT_SRC_NONE;
    }

    /* Still nothing — ambiguous, or the table does not describe this
     * board. Fall back to the fleet-wide conventions so the interface
     * can come up and ask, rather than leaving the operator a dark
     * screen and a question they cannot see. `source` stays NONE, so the
     * report keeps saying UNDECIDED. */
    if (!out->board) {
        out->board  = frank_board_fallback();
        out->source = DETECT_SRC_NONE;
    }

    /* A disagreement is only meaningful when the fingerprint actually
     * preferred something. When two descriptors tie, `auto_guess` is
     * whichever the table
     * happens to list first, and warning that the declared board
     * "does not look like" an arbitrary tie-break is worse than saying
     * nothing: it teaches the operator to ignore the one warning that
     * catches a genuinely wrong flash.
     *
     * So: no warning if the fingerprint was ambiguous and the declared
     * board is one of the boards that tied. */
    bool declared_is_a_candidate = false;
    for (unsigned i = 0; i < out->candidate_count; i++)
        if (out->board && out->candidates[i]->id == out->board->id)
            declared_is_a_candidate = true;

    out->disagrees = out->board && out->auto_guess &&
                     out->board->id != FRANK_BOARD_UNKNOWN &&
                     out->board->id != out->auto_guess->id &&
                     !(out->ambiguous && declared_is_a_candidate);
}

void detect_benchmark(detect_result_t *out) {
    out->flash_read_kbps = mem_test_flash_read_kbps(1u * 1024 * 1024);

    if (out->psram_bytes) {
        out->psram_sweep_run = true;
        out->psram_sweep_ok  = mem_test_psram_sweep(out->psram_bytes,
                                                    &out->psram_write_kbps,
                                                    &out->psram_read_kbps,
                                                    &out->psram_byte_errors);
    }
}

/* ------------------------------------------------------------------ */
/* Reporting                                                           */
/* ------------------------------------------------------------------ */

const char *detect_source_name(detect_source_t s) {
    switch (s) {
        case DETECT_SRC_COMPILED:      return "compiled-in";
        case DETECT_SRC_FLASH_RECORD:  return "FRANKID record";
        case DETECT_SRC_SD_CONFIG:     return "frank.cfg";
        case DETECT_SRC_AUTO:          return "autodetect";
        case DETECT_SRC_OPERATOR:      return "operator";
        default:                       return "undecided";
    }
}

void detect_report(const detect_result_t *r) {
    printf("\n--- board detection ---\n");

    printf("  silicon    %s rev %u, flash %06X (%u MB)\n",
           frank_mcu_class_name(r->mcu), (unsigned)r->chip_rev,
           (unsigned)r->flash_jedec,
           (unsigned)(r->flash_bytes / (1024u * 1024u)));

    printf("  unit id    %02X%02X%02X%02X%02X%02X%02X%02X\n",
           r->chip_id[0], r->chip_id[1], r->chip_id[2], r->chip_id[3],
           r->chip_id[4], r->chip_id[5], r->chip_id[6], r->chip_id[7]);

    if (r->psram_cs_found != PIN_NC)
        printf("  psram      %u MB on CS GP%d\n",
               (unsigned)(r->psram_bytes / (1024u * 1024u)),
               (int)r->psram_cs_found);
    else
        printf("  psram      none responded\n");

    printf("  i2c        DS3231:%s  RV-3032:%s  TLV320:%s  ES8311:%s  PCF8574:%s\n",
           r->i2c_ds3231 ? "yes" : "no", r->i2c_rv3032 ? "yes" : "no",
           r->i2c_tlv320 ? "yes" : "no", r->i2c_es8311 ? "yes" : "no",
           r->i2c_pcf8574 ? "yes" : "no");

    if (r->i2c_addr_n) {
        printf("  i2c bus    ");
        for (unsigned i = 0; i < r->i2c_addr_n; i++)
            printf("0x%02X ", r->i2c_addr[i]);
        printf(" (%u attempt%s)\n", r->i2c_attempts,
               r->i2c_attempts == 1 ? "" : "s");
    } else if (r->i2c_scl_low || r->i2c_sda_low) {
        printf("  i2c bus    %s held low after %u attempts - not a slave, "
               "nothing here stretches the clock\n",
               r->i2c_sda_low && r->i2c_scl_low ? "SDA and SCL"
                               : (r->i2c_sda_low ? "SDA" : "SCL"),
               r->i2c_attempts);
    } else {
        printf("  i2c bus    idles high, nothing answered (%u attempts)\n",
               r->i2c_attempts);
    }

    if (r->onewire_found)
        printf("  1-wire     DS2401 on GP%d, serial %02X%02X%02X%02X%02X%02X\n",
               (int)r->onewire_pin, r->onewire_rom[6], r->onewire_rom[5],
               r->onewire_rom[4], r->onewire_rom[3], r->onewire_rom[2],
               r->onewire_rom[1]);
    else
        printf("  1-wire     no DS2401\n");

    printf("  link peer  %s\n", r->link_peer ? "answered" : "silent");

    printf("  candidates ");
    for (unsigned i = 0; i < r->candidate_count; i++)
        printf("%s%s", i ? ", " : "", r->candidates[i]->slug);
    printf("\n");

    printf("  fingerprint %u/%u pins, margin %d%%%s\n",
           r->best_score, r->best_of, r->margin / 10,
           r->ambiguous ? "  AMBIGUOUS" : "");

    if (r->mismatch_count) {
        /* What was expected and what was there, because the pin number
         * alone does not say which way a signature is wrong — and a
         * signature written from a schematic is exactly the thing that
         * needs correcting from a board. */
        printf("  disagreed  ");
        for (unsigned i = 0; i < r->mismatch_count; i++) {
            const unsigned pin = (unsigned)r->mismatch[i];
            pinsig_t want = PINSIG_DONTCARE;
            if (r->auto_guess)
                for (unsigned e = 0; e < r->auto_guess->sig_len; e++)
                    if (r->auto_guess->sig[e].pin == pin)
                        want = r->auto_guess->sig[e].expect;
            printf("GP%u(want %s, read %s) ", pin,
                   pinsig_name(want), pinsig_name(r->mismatch_got[i]));
        }
        printf("\n");
    }

    printf("  verdict    %s  (%s)\n",
           (r->board && r->source != DETECT_SRC_NONE) ? r->board->name
                                                      : "UNDECIDED",
           detect_source_name(r->source));

    if (r->disagrees)
        printf("  ** WARNING: declared board is %s but the pins look like "
               "%s. Either this image was flashed onto the wrong board, or "
               "something on this one is broken. **\n",
               r->board->slug, r->auto_guess->slug);

    if (r->ambiguous && r->source == DETECT_SRC_NONE)
        printf("  ** Two boards fit equally well and nothing has declared "
               "which this is. Use `board set <slug>` to settle it once; "
               "the answer is stored in flash. **\n");

    if (r->board && r->board->manual_note)
        printf("  note       %s\n", r->board->manual_note);

    printf("\n");
}
