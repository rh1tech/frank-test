/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * frank_next_b_slave.h — the FRANK Next rev B slave's differences from the
 * Core 2 / FRANK Next rev A slave (frank_core2u_board.h), from the frank-lab
 * frank_next2 netlist (frank-sdk boards/sb.yaml). Included after it.
 *
 * The link is rev A's mirrored: the data run D7..D0 upwards, CLK and VALID
 * below them. Both ends send at the full rate as they are, and each turns
 * the words it receives back: this side bus A, the master bus B
 * (tests/link_diag.c, FRANK_BOARD_NEXT_B).
 * PSRAM (GPIO0) and the console UART (GPIO24/25, J6) are where they were.
 * GPIO26-29 are the RM2 radio's SPI now: there is no LED to beat.
 */
#ifndef FRANK_NEXT_B_SLAVE_H
#define FRANK_NEXT_B_SLAVE_H

#undef S_LINK_A_DATA_BASE
#undef S_LINK_A_CLK
#undef S_LINK_A_VALID
#undef S_LINK_B_DATA_BASE
#undef S_LINK_B_CLK
#undef S_LINK_B_VALID
#undef S_LINK_FS
#undef S_LINK_DB_IN
#undef S_LINK_DB_OUT
#undef S_LED_PIN

#define S_LINK_A_DATA_BASE   16   /* GPIO16..23 = D7..D0, master -> slave (RX) */
#define S_LINK_A_CLK         15
#define S_LINK_A_VALID       14
#define S_LINK_A_REVERSED     1

#define S_LINK_B_DATA_BASE    6   /* GPIO6..13 = D7..D0, slave -> master (TX) */
#define S_LINK_B_CLK          4
#define S_LINK_B_VALID        5
#define S_LINK_B_REVERSED     1

#define S_LINK_FS             3   /* in  */
#define S_LINK_DB_IN          2   /* DB_MS, in  */
#define S_LINK_DB_OUT         1   /* DB_SM, out */

/* No status LED on this slave: GP26, the Core 2's LED, is the RM2's chip
 * select here (boards/frank_next_b_slave.h), and the heartbeat would
 * drive it under the radio. */
#undef S_LED_PIN

/* the RM2 (CYW43439): CS 26, DATA 27, WL_ON/BT_ON 28, CLK 29 */

#endif
