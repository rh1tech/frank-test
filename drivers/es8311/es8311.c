/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * es8311.c — bringing up the Olimex RP2350pc's ES8311. See es8311.h.
 */

#include "es8311.h"

#include "i2c_bb.h"

#include "pico/stdlib.h"

#include <stddef.h>

#define REG_RESET      0x00
#define REG_CLK1       0x01   /* clock enables, MCLK source (bit 7: 0 = MCLK pin) */
#define REG_CLK2       0x02   /* pre-divider, pre-multiplier */
#define REG_CLK3       0x03   /* fs mode, ADC oversampling */
#define REG_CLK4       0x04   /* DAC oversampling */
#define REG_CLK5       0x05   /* ADC and DAC clock dividers */
#define REG_CLK6       0x06   /* BCLK: inversion, divider (master only) */
#define REG_CLK7       0x07   /* LRCK divider, high (master only) */
#define REG_CLK8       0x08   /* LRCK divider, low */
#define REG_SDP_IN     0x09   /* the DAC's serial port: format, word length */
#define REG_SDP_OUT    0x0A
#define REG_SYS_0B     0x0B
#define REG_SYS_0C     0x0C
#define REG_SYS_PWR    0x0D   /* analog power */
#define REG_SYS_0E     0x0E
#define REG_SYS_10     0x10
#define REG_SYS_11     0x11
#define REG_SYS_DAC    0x12   /* DAC power */
#define REG_SYS_OUT    0x13   /* output drive */
#define REG_SYS_14     0x14
#define REG_ADC_15     0x15
#define REG_ADC_16     0x16
#define REG_ADC_VOL    0x17
#define REG_ADC_1B     0x1B
#define REG_ADC_1C     0x1C
#define REG_DAC_MUTE   0x31
#define REG_DAC_VOL    0x32
#define REG_DAC_37     0x37
#define REG_GPIO_45    0x45
#define REG_CHIP_ID1   0xFD
#define REG_CHIP_ID2   0xFE

static bool wr(unsigned sda, unsigned scl, uint8_t reg, uint8_t val) {
    const uint8_t buf[2] = { reg, val };
    return i2c_bb_write(sda, scl, ES8311_ADDR, buf, sizeof(buf));
}

bool es8311_identify(unsigned sda, unsigned scl) {
    uint8_t id[2] = { 0, 0 };
    i2c_bb_init(sda, scl);
    const bool ok = i2c_bb_read_regs(sda, scl, ES8311_ADDR, REG_CHIP_ID1, &id[0], 1) &&
                    i2c_bb_read_regs(sda, scl, ES8311_ADDR, REG_CHIP_ID2, &id[1], 1);
    i2c_bb_release(sda, scl);
    return ok && id[0] == 0x83u && id[1] == 0x11u;
}

bool es8311_init(unsigned sda, unsigned scl) {
    /* MCLK = 256 fs: pre-divider 1, multiplier 1, ADC and DAC dividers 1,
     * single-speed, oversampling 0x10 - the reference table's line for
     * 11.2896 MHz at 44.1 kHz, and every other 256 fs pair is the same. */
    static const struct { uint8_t reg, val; } seq[] = {
        { REG_RESET,  0x1F },   /* reset everything */
        { REG_RESET,  0x00 },
        { REG_CLK1,   0x30 },
        { REG_CLK2,   0x00 },
        { REG_CLK3,   0x10 },
        { REG_ADC_16, 0x24 },
        { REG_CLK4,   0x10 },
        { REG_CLK5,   0x00 },
        { REG_SYS_0B, 0x00 },
        { REG_SYS_0C, 0x00 },
        { REG_SYS_10, 0x1F },
        { REG_SYS_11, 0x7F },
        { REG_RESET,  0x80 },   /* on, slave (bit 6 clear) */
        { REG_CLK1,   0x3F },   /* every clock on, MCLK from the MCLK pin */
        { REG_CLK6,   0x03 },   /* BCLK not inverted */
        { REG_CLK7,   0x00 },
        { REG_CLK8,   0xFF },
        { REG_SYS_OUT, 0x10 },  /* output drive on */
        { REG_ADC_1B, 0x0A },
        { REG_ADC_1C, 0x6A },
        { REG_SDP_IN,  0x0C },  /* I2S, 16-bit, DAC not muted at the port */
        { REG_SDP_OUT, 0x0C },
        { REG_ADC_VOL, 0xBF },
        { REG_SYS_0E, 0x02 },
        { REG_SYS_DAC, 0x00 },  /* DAC powered */
        { REG_SYS_14, 0x1A },
        { REG_SYS_PWR, 0x01 },  /* analog powered */
        { REG_ADC_15, 0x40 },
        { REG_DAC_37, 0x08 },   /* DAC equaliser bypassed */
        { REG_GPIO_45, 0x00 },
        { REG_DAC_VOL, 0xBF },  /* 0 dB */
        { REG_DAC_MUTE, 0x00 }, /* unmuted */
    };

    i2c_bb_init(sda, scl);
    bool ok = true;
    for (size_t i = 0; ok && i < sizeof(seq) / sizeof(seq[0]); i++) {
        ok = wr(sda, scl, seq[i].reg, seq[i].val);
        if (i == 0) sleep_ms(20);   /* the reset needs a moment */
    }
    i2c_bb_release(sda, scl);
    return ok;
}

bool es8311_quiet(unsigned sda, unsigned scl) {
    i2c_bb_init(sda, scl);
    const bool ok = wr(sda, scl, REG_DAC_MUTE, 0x60) &&   /* soft mute, both bits */
                    wr(sda, scl, REG_SYS_DAC, 0x02);      /* DAC powered down */
    i2c_bb_release(sda, scl);
    return ok;
}
