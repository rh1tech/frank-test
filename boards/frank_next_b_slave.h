// -----------------------------------------------------
// NOTE: THIS HEADER IS ALSO INCLUDED BY ASSEMBLER SO
//       SHOULD ONLY CONSIST OF PREPROCESSOR DIRECTIVES
// -----------------------------------------------------
//
// FRANK Next rev B (2.xx) - the slave, U2, an RP2350A.
//
// Not frank_core2u_slave: the link moved on this side. Bus A arrives on
// GP16-23 with its clock and VALID on GP15/GP14, bus B leaves on GP6-13
// with GP4/GP5, FS and the doorbells are GP3/GP2/GP1, and both buses run
// D0 to D7 on descending pins. common/frank_core2u_board.h carries the
// pins under FRANK_NEXT_B_SLAVE. The status LED went; an RM2 (CYW43439)
// came, on GP26-29 in the Pico W arrangement - one DATA pin with 470R to
// DATA_OUT and 10K to IRQ.
//
// Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
// https://github.com/rh1tech/frank-test
// SPDX-License-Identifier: GPL-3.0-or-later
//
#ifndef _BOARDS_FRANK_NEXT_B_SLAVE_H
#define _BOARDS_FRANK_NEXT_B_SLAVE_H

pico_board_cmake_set(PICO_PLATFORM, rp2350)
pico_board_cmake_set(PICO_CYW43_SUPPORTED, 1)

#define FRANK_NEXT_B_SLAVE

#define PICO_RP2350A 1

// J6
#ifndef PICO_DEFAULT_UART
#define PICO_DEFAULT_UART 1
#endif
#ifndef PICO_DEFAULT_UART_TX_PIN
#define PICO_DEFAULT_UART_TX_PIN 24
#endif
#ifndef PICO_DEFAULT_UART_RX_PIN
#define PICO_DEFAULT_UART_RX_PIN 25
#endif

#define PICO_BOOT_STAGE2_CHOOSE_W25Q080 1
#ifndef PICO_FLASH_SPI_CLKDIV
#define PICO_FLASH_SPI_CLKDIV 2
#endif
pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (16 * 1024 * 1024))
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (16 * 1024 * 1024)
#endif

pico_board_cmake_set_default(PICO_RP2350_A2_SUPPORTED, 1)
#ifndef PICO_RP2350_A2_SUPPORTED
#define PICO_RP2350_A2_SUPPORTED 1
#endif

// RM2 (U1). pio1, because the link has pio0.
#define CYW43_DEFAULT_PIN_WL_REG_ON   28u
#define CYW43_DEFAULT_PIN_WL_DATA_OUT 27u
#define CYW43_DEFAULT_PIN_WL_DATA_IN  27u
#define CYW43_DEFAULT_PIN_WL_HOST_WAKE 27u
#define CYW43_DEFAULT_PIN_WL_CLOCK    29u
#define CYW43_DEFAULT_PIN_WL_CS       26u
#define CYW43_SPI_PIO_PREFERRED_PIO   1
// The SDK divides clk_sys by 2 for the module's SPI, which is 37.5 MHz on
// a Pico 2 W at 150 MHz and 63 MHz on this slave at 252 - above the
// CYW43439's 50. Four gives 31.5.
#define CYW43_PIO_CLOCK_DIV_INT 4
// Nothing on this board reads VBUS or VSYS through the module.
#define CYW43_USES_VSYS_PIN 0
#define CYW43_WL_GPIO_COUNT 3

#endif
