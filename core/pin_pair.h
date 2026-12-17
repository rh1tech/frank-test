/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * pin_pair.h — the adjacent-pin connection probe.
 */
#ifndef PIN_PAIR_H
#define PIN_PAIR_H

/* Probe pin0 and pin1 for a connection between them and return the
 * frank-msx testPins() code: bit 0 set means connected. Leaves both pads
 * with the functions they had. */
int pin_pair_test(unsigned pin0, unsigned pin1);

#endif /* PIN_PAIR_H */
