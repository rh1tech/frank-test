/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/* The chip code is frank-sdk's (frank-sdk/drivers/rtc, frank/rtc.h), which
 * started as this file and also knows the RV-3032 of the new FRANK mini.
 * What stays here is the bus: the bit-banged I2C on the pair the
 * descriptor names, claimed for each call and let go after it, and the
 * chip as detection found it - no extra probing on the way in. */

#include "rtc_ds3231.h"

#include "frank/rtc.h"
#include "i2c_bb.h"

#include <string.h>

typedef struct {
    unsigned sda, scl;
} bb_bus_t;

static bool bb_read(void *ctx, uint8_t addr7, uint8_t reg, uint8_t *buf, size_t n) {
    const bb_bus_t *b = ctx;
    return i2c_bb_read_regs(b->sda, b->scl, addr7, reg, buf, n);
}

static bool bb_write(void *ctx, uint8_t addr7, const uint8_t *buf, size_t n) {
    const bb_bus_t *b = ctx;
    return i2c_bb_write(b->sda, b->scl, addr7, buf, n);
}

/* The pins and the chip, or false when this board has no clock to reach. */
static bool rtc_bus(const detect_result_t *d, bb_bus_t *bus, frank_rtc_t *r) {
    if (!d || !(d->i2c_ds3231 || d->i2c_rv3032) || !d->board) return false;

    const frank_pins_t *p = &d->board->pins;
    if (p->i2c_sda == PIN_NC || p->i2c_scl == PIN_NC) return false;

    bus->sda = (unsigned)p->i2c_sda;
    bus->scl = (unsigned)p->i2c_scl;
    r->chip = d->i2c_ds3231 ? FRANK_RTC_DS3231 : FRANK_RTC_RV3032;
    r->rd = bb_read;
    r->wr = bb_write;
    r->ctx = bus;
    return true;
}

bool rtc_present(const detect_result_t *d) {
    bb_bus_t bus;
    frank_rtc_t r;
    return rtc_bus(d, &bus, &r);
}

uint8_t rtc_days_in_month(uint16_t year, uint8_t mon) {
    return frank_rtc_days_in_month(year, mon);
}

/* rtc_time_t and frank_rtc_time_t are the same fields in the same order */
_Static_assert(sizeof(rtc_time_t) == sizeof(frank_rtc_time_t), "rtc_time_t");

bool rtc_time_valid(const rtc_time_t *t) {
    return frank_rtc_time_valid((const frank_rtc_time_t *)t);
}

bool rtc_read(const detect_result_t *d, rtc_time_t *out, bool *osf) {
    bb_bus_t bus;
    frank_rtc_t r;
    if (!out || !rtc_bus(d, &bus, &r)) return false;

    i2c_bb_init(bus.sda, bus.scl);
    const bool ok = frank_rtc_read(&r, (frank_rtc_time_t *)out, osf);
    i2c_bb_release(bus.sda, bus.scl);
    return ok;
}

/* Set the clock and clear OSF inside the same claim of the bus, so a
 * half-applied set cannot leave the flag disagreeing with the time. */
bool rtc_set(const detect_result_t *d, const rtc_time_t *t) {
    bb_bus_t bus;
    frank_rtc_t r;
    if (!rtc_time_valid(t) || !rtc_bus(d, &bus, &r)) return false;

    i2c_bb_init(bus.sda, bus.scl);
    const bool ok = frank_rtc_set(&r, (const frank_rtc_time_t *)t);
    i2c_bb_release(bus.sda, bus.scl);
    return ok;
}

bool rtc_clear_osf(const detect_result_t *d) {
    bb_bus_t bus;
    frank_rtc_t r;
    if (!rtc_bus(d, &bus, &r)) return false;

    i2c_bb_init(bus.sda, bus.scl);
    const bool ok = frank_rtc_clear_lost(&r);
    i2c_bb_release(bus.sda, bus.scl);
    return ok;
}

const char *rtc_chip_name(const detect_result_t *d) {
    bb_bus_t bus;
    frank_rtc_t r;
    return rtc_bus(d, &bus, &r) ? frank_rtc_chip_name(r.chip) : "none";
}

bool rtc_reg(const detect_result_t *d, uint8_t reg, uint8_t *v, bool write) {
    bb_bus_t bus;
    frank_rtc_t r;
    if (!v || !rtc_bus(d, &bus, &r)) return false;

    i2c_bb_init(bus.sda, bus.scl);
    const bool ok = write ? frank_rtc_reg_write(&r, reg, *v) : frank_rtc_reg_read(&r, reg, v);
    i2c_bb_release(bus.sda, bus.scl);
    return ok;
}

bool rtc_backup(const detect_result_t *d, bool enable, bool *on) {
    bb_bus_t bus;
    frank_rtc_t r;
    if (!rtc_bus(d, &bus, &r)) return false;

    i2c_bb_init(bus.sda, bus.scl);
    bool ok = !enable || frank_rtc_enable_backup(&r, true);
    if (on) *on = frank_rtc_backup_on(&r);
    i2c_bb_release(bus.sda, bus.scl);
    return ok;
}

void rtc_build_time(rtc_time_t *out) {
    if (!out) return;

    /* __DATE__ is "Mmm dd yyyy" and __TIME__ is "hh:mm:ss", both fixed
     * width, both guaranteed by the standard. Parsed rather than
     * preprocessed into a number because there is no way to do the
     * latter in C without a build step, and this costs nothing. */
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *d = __DATE__;
    const char *t = __TIME__;

    uint8_t mon = 1;
    for (uint8_t i = 0; i < 12u; i++) {
        if (d[0] == months[i * 3] && d[1] == months[i * 3 + 1] &&
            d[2] == months[i * 3 + 2]) { mon = (uint8_t)(i + 1u); break; }
    }

    out->mon  = mon;
    /* Day is space-padded below ten, so the tens digit may not be one. */
    out->day  = (uint8_t)((d[4] == ' ' ? 0u : (unsigned)(d[4] - '0') * 10u)
                          + (unsigned)(d[5] - '0'));
    out->year = (uint16_t)((d[7] - '0') * 1000 + (d[8] - '0') * 100 +
                           (d[9] - '0') * 10 + (d[10] - '0'));
    out->hour = (uint8_t)((t[0] - '0') * 10 + (t[1] - '0'));
    out->min  = (uint8_t)((t[3] - '0') * 10 + (t[4] - '0'));
    out->sec  = 0;

    if (!rtc_time_valid(out)) {
        const rtc_time_t fallback = { 2026u, 1u, 1u, 0u, 0u, 0u };
        *out = fallback;
    }
}
