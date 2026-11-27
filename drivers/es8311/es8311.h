/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * es8311.h — the Olimex RP2350pc's codec, an Everest ES8311, over I2C.
 *
 * At 0x18, the TLV320's address too: es8311_identify() reads the chip ID
 * (0xFD, 0xFE = 0x83, 0x11) so detection can tell the two apart.
 *
 * Slave on the bus: the RP2350 sends BCLK and LRCK and the master clock at
 * 256 fs (GPOUT1 on GP23 there). Mono: one DAC, whose OUTP and OUTN reach
 * the jack's two sides in opposite phase and the board's amplifier.
 *
 * The register sequence is Espressif's reference driver's (es8311.c in
 * esp-adf / esp-codec-dev) for MCLK = 256 fs, 16-bit I2S, DAC only. Not yet
 * heard on a board: the bench listens only to HDMI.
 */
#ifndef ES8311_H
#define ES8311_H

#include <stdbool.h>
#include <stdint.h>

#define ES8311_ADDR 0x18u

/* True when the part at 0x18 reads back the ES8311's chip ID. */
bool es8311_identify(unsigned sda, unsigned scl);

/* Reset, clocks from the MCLK pin at 256 fs, 16-bit I2S in, DAC and output
 * stage on, 0 dB, unmuted. The MCLK should already be running. */
bool es8311_init(unsigned sda, unsigned scl);

/* DAC muted and powered down. */
bool es8311_quiet(unsigned sda, unsigned scl);

#endif /* ES8311_H */
