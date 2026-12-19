#
# FRANK universal test firmware — application
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# SPDX-License-Identifier: GPL-3.0-or-later
#
cmake_minimum_required(VERSION 3.13)
set(FW_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)
# The board headers are frank-sdk's build targets (boards/gen, generated from
# its boards/*.yaml). The image still finds its board at run time; the
# header only names the package, the flash and the console UART.
set(FRANK_SDK_DIR ${FW_ROOT}/frank-sdk)
set(PICO_BOARD_HEADER_DIRS ${FRANK_SDK_DIR}/boards/gen CACHE PATH "" FORCE)
if(NOT DEFINED PICO_BOARD)
    set(PICO_BOARD "frank_c2" CACHE STRING "" FORCE)
endif()
# frank-test's own names before the headers moved, still taken
set(_frank_legacy_boards
    frank_a=frank_ga frank_b=frank_gb frank_next=frank_na frank_nx=frank_na frank_xt8086=frank_xt
    frank_core2_master=frank_c2 frank_core2_slave=frank_sl
    frank_core2u_master=frank_c2 frank_core2u_slave=frank_sl)
foreach(_m ${_frank_legacy_boards})
    string(REPLACE "=" ";" _m ${_m})
    list(GET _m 0 _old)
    list(GET _m 1 _new)
    if(PICO_BOARD STREQUAL _old)
        message(STATUS "PICO_BOARD ${_old} is frank-sdk's ${_new} now")
        set(PICO_BOARD ${_new} CACHE STRING "" FORCE)
    endif()
endforeach()
# frank_a.h named the Pico 2 module's LED, GP25, and video_test_pins() keeps
# off it: on a board detection cannot place (the fallback descriptor claims
# no LED) the short scan would otherwise read the LED as a short. frank-sdk's
# GA names no pins at all.
if(PICO_BOARD STREQUAL "frank_ga")
    add_compile_definitions(PICO_DEFAULT_LED_PIN=25)
endif()

# Version, from version.txt at the repo root: "MAJOR MINOR", rendered as
# MAJOR.MM. One file is the single source of truth for the banner, the
# About box and the release artefact names — release.sh writes it and
# everything else reads it, so a release cannot ship a binary whose
# reported version disagrees with its filename.
file(READ ${FW_ROOT}/version.txt _frank_ver_raw)
string(STRIP "${_frank_ver_raw}" _frank_ver_raw)
string(REPLACE " " ";" _frank_ver_list "${_frank_ver_raw}")
list(GET _frank_ver_list 0 _frank_major)
list(GET _frank_ver_list 1 _frank_minor)
string(LENGTH "${_frank_minor}" _frank_minor_len)
if(_frank_minor_len LESS 2)
    set(_frank_minor "0${_frank_minor}")
endif()
set(FRANK_VERSION "${_frank_major}.${_frank_minor}")
message(STATUS "FRANK test firmware version ${FRANK_VERSION}")

# FRANK Z0: the USB HID host on J7's PIO-USB port, GP21/GP22, because the
# native port (J8) is device-only and is the board's power input. Every
# other board keeps the host on the native port. pio0 is free on this
# board - no link, no PIO video - and DMA 9 is spoken for by nobody; see
# usbhid_init(). PICO_PIO_USB_PATH has to be set before pico_sdk_init():
# TinyUSB's family script reads it there and creates tinyusb_pico_pio_usb.
if(PICO_BOARD STREQUAL "frank_fz")
    set(USB_HID_PIO_USB ON)
    set(USB_HID_PIO_DP_PIN 21)
    set(USB_HID_PIO_NUM 0)
    set(USB_HID_PIO_DMA_CH 9)
    set(PICO_PIO_USB_PATH ${FRANK_SDK_DIR}/drivers/input/pio_usb)
# FRANK Nano: the same arrangement on its USB-A port, D+ GP20 / D- GP21. Its
# native USB-C is device-only too, and carries the console; nothing on the
# board uses pio0 or DMA 9.
elseif(PICO_BOARD STREQUAL "frank_fn")
    set(USB_HID_PIO_USB ON)
    set(USB_HID_PIO_DP_PIN 20)
    set(USB_HID_PIO_NUM 0)
    set(USB_HID_PIO_DMA_CH 9)
    set(PICO_PIO_USB_PATH ${FRANK_SDK_DIR}/drivers/input/pio_usb)
# The Waveshare RP2350-PiZero (frank-sdk's Z0 target; the fleet's z0pa):
# its "PIO-USB" USB-C socket, D+ GP28 / D- GP29. pio0 is its PIO HDMI and
# pio2 the NES pad, so the host takes pio1 and PS/2, which lives there, is
# left off in this image - frank-dos does the same on this board. (frank_z0
# used to be frank-test's name for the FRANK Z0, which is frank_fz.)
elseif(PICO_BOARD STREQUAL "frank_z0")
    set(USB_HID_PIO_USB ON)
    set(USB_HID_PIO_DP_PIN 28)
    set(USB_HID_PIO_NUM 1)
    set(USB_HID_PIO_DMA_CH 9)
    set(PICO_PIO_USB_PATH ${FRANK_SDK_DIR}/drivers/input/pio_usb)
    set(FRANK_NO_PS2 ON)
else()
    set(USB_HID_PIO_USB OFF)
endif()

# frank-sdk's platform: reboot (core 1 off, PSRAM out of QPI, the boot clock
# and voltage back), the console protocol (~BOOT~, ~RST~, ~C cmd~), crash
# capture, its linker script (a 32 KB main stack of its own). As a run-time
# board: nothing board-specific before main(), no boot guard, no watchdog -
# detection reads idle pins, and the overclock campaign owns the watchdog
# and scratch[0..3]. Its USB host stays frank-test's.
string(REGEX REPLACE "^frank_" "" _frank_board_id "${PICO_BOARD}")
string(TOUPPER "${_frank_board_id}" _frank_board_id)
set(FRANK_BOARD ${_frank_board_id} CACHE STRING "" FORCE)
set(FRANK_RUNTIME_BOARD ON CACHE BOOL "" FORCE)
set(FRANK_USB_HOST none CACHE STRING "" FORCE)
include(${FRANK_SDK_DIR}/cmake/board.cmake)
# Any other board whose keyboard port is PIO-USB and whose native port is
# not a host (zeroFRANK, the Fruit Jam): its pins and PIO from its board
# file, DMA 9 as on the three above.
if(NOT USB_HID_PIO_USB AND FRANK_BOARD_PIO_USB_DP AND NOT FRANK_BOARD_USB_NATIVE STREQUAL "host")
    set(USB_HID_PIO_USB ON)
    set(USB_HID_PIO_DP_PIN ${FRANK_BOARD_PIO_USB_DP})
    if(FRANK_BOARD_PIO_PIO_USB STREQUAL "")
        set(USB_HID_PIO_NUM 0)
    else()
        set(USB_HID_PIO_NUM ${FRANK_BOARD_PIO_PIO_USB})
    endif()
    set(USB_HID_PIO_DMA_CH 9)
endif()
if(USB_HID_PIO_USB)
    set(PICO_PIO_USB_PATH ${FRANK_SDK_DIR}/drivers/input/pio_usb)
endif()

include(${FW_ROOT}/pico_sdk_import.cmake)
project(frank-test C CXX ASM)
set(CMAKE_C_STANDARD 11)
pico_sdk_init()

add_subdirectory(${FRANK_SDK_DIR} frank-sdk)
add_subdirectory(${FW_ROOT}/drivers/pico_hdmi pico_hdmi)
add_subdirectory(${FW_ROOT}/core core)
# One image per board: the fleet descriptor whose target is this build's
# frank-sdk board (boards/fleet/*.yaml, `target: <ID>`) is the board, and
# detection's tier 3 takes it whatever the pins say. Detection still runs
# and reports what it saw, which is the check that the right image went on.
# The generic targets (GA, GB) and those no descriptor names keep finding
# their board at run time.
set(FRANK_TEST_BOARD_SLUG "")
file(GLOB _fleet ${FRANK_SDK_DIR}/boards/fleet/*.yaml)
foreach(_f ${_fleet})
    file(STRINGS ${_f} _t REGEX "^target: ${FRANK_BOARD}$")
    if(_t)
        file(STRINGS ${_f} _slug REGEX "^slug: ")
        string(REGEX REPLACE "^slug: *" "" _slug "${_slug}")
        if(FRANK_TEST_BOARD_SLUG)
            message(FATAL_ERROR "frank-test: two fleet boards name target ${FRANK_BOARD}: ${FRANK_TEST_BOARD_SLUG} and ${_slug}")
        endif()
        set(FRANK_TEST_BOARD_SLUG ${_slug})
    endif()
endforeach()
if(FRANK_TEST_BOARD_SLUG)
    message(STATUS "frank-test: the image is ${FRANK_TEST_BOARD_SLUG}'s (${FRANK_BOARD})")
    target_compile_definitions(frank_core PRIVATE FRANK_BOARD_COMPILED="${FRANK_TEST_BOARD_SLUG}")
else()
    message(STATUS "frank-test: ${FRANK_BOARD} names no fleet board: found at run time")
endif()

# The clock the image boots at: 252 (the stock pairing with HSTX), 378 or
# 504, each at oc_vreg_for_clock()'s voltage. File > Clocks and Voltage
# still moves it for one boot. HSTX takes 126 MHz from any of the three.
# The one-pin composite needs exactly 315 (88 x the NTSC subcarrier) and
# is the only output that boots there; the 8-pin encoder runs at 504.
set(FRANK_BOOT_MHZ 252 CACHE STRING "The clock the image boots at: 252, 378 or 504 MHz (cvbs: 315)")
set_property(CACHE FRANK_BOOT_MHZ PROPERTY STRINGS 252 378 504 315)
if(FRANK_VIDEO_OUT STREQUAL "cvbs")
    set(FRANK_BOOT_MHZ 315 CACHE STRING "" FORCE)
elseif(NOT FRANK_BOOT_MHZ MATCHES "^(252|378|504)$")
    message(FATAL_ERROR "frank-test: FRANK_BOOT_MHZ must be 252, 378 or 504, not ${FRANK_BOOT_MHZ}")
elseif(FRANK_VIDEO_OUT STREQUAL "composite" AND NOT FRANK_BOOT_MHZ EQUAL 504)
    message(FATAL_ERROR "frank-test: the 8-pin composite encoder runs at 504 MHz, not ${FRANK_BOOT_MHZ}")
endif()
target_compile_definitions(frank_core PUBLIC FRANK_BOOT_MHZ=${FRANK_BOOT_MHZ})
if(FRANK_NO_PS2)
    add_compile_definitions(FRANK_NO_PS2=1)
endif()

# Which output the image opens. Nothing is detected: release.sh builds one
# image per output the board wires, and the Video menu or a key held at
# boot (H, V, C) switches a running board to another. A board that does
# not wire the requested output falls back to the one it has. composite
# is the 8-pin encoder on the ladder, cvbs the one-pin output; both open
# as VIDEO_COMPOSITE ('c'), and the board's pins decide which backend.
set(FRANK_VIDEO_OUT "hdmi" CACHE STRING "Video output the image opens: hdmi, vga, composite or cvbs")
set_property(CACHE FRANK_VIDEO_OUT PROPERTY STRINGS hdmi vga composite cvbs)
if(NOT FRANK_VIDEO_OUT MATCHES "^(hdmi|vga|composite|cvbs)$")
    message(FATAL_ERROR "FRANK_VIDEO_OUT must be hdmi, vga, composite or cvbs, not '${FRANK_VIDEO_OUT}'")
endif()
string(SUBSTRING "${FRANK_VIDEO_OUT}" 0 1 _vkey)
if(_vkey STREQUAL "c")
    set(_vkey "composite")     # cvbs too: VIDEO_COMPOSITE
else()
    set(_vkey "${FRANK_VIDEO_OUT}")
endif()
target_compile_definitions(frank_core PRIVATE FRANK_VIDEO_COMPILED="${_vkey}")
add_subdirectory(${FW_ROOT}/ui   ui)

add_executable(frank-test
    main.c
    dlg_audio.c
    dlg_nespad.c
    report.c
    dlg_burnin.c
    dlg_overclock.c
    dlg_octune.c
    dlg_rtc.c
    dlg_help.c
    dlg_keys.c
    dlg_matrix.c
    dlg_led.c
    dlg_slave.c
    dlg_ps2.c
    dlg_tape.c
    ${FW_ROOT}/core/registry.c

    # A filesystem, for the report only. The tests deliberately do not
    # use one - see tests_sd.c - and this is invoked from a menu rather
    # than by every run.
    ${FW_ROOT}/drivers/fatfs/ff.c
    ${FW_ROOT}/drivers/fatfs/ffsystem.c
    ${FW_ROOT}/drivers/fatfs/diskio.c
    ${FW_ROOT}/drivers/sdblock/sdblock.c

    # PIO HDMI, for the boards HSTX cannot reach. Vendored from murmnes,
    # which already drives the Waveshare PiZero this is here for.
    ${FW_ROOT}/drivers/pcm5122/pcm5122.c
    ${FW_ROOT}/drivers/tlv320/tlv320.c
    ${FW_ROOT}/drivers/hdmi_pio/hdmi.c
    ${FW_ROOT}/drivers/hdmi_pio/hdmi_scanline.S

    # ...and its VGA half, for xt8086, whose ladder is on GP30-37 where
    # the HSTX cannot follow. One file, two halves, sharing PIO0,
    # DMA_IRQ_0 and conv_color[]; SELECT_VGA picks which one runs, and
    # only one video backend is ever brought up.
    ${FW_ROOT}/drivers/hdmi_pio/vga.c

    ${FW_ROOT}/tests/tests_memory.c
    ${FW_ROOT}/tests/tests_board.c
    ${FW_ROOT}/tests/tests_psram_spi.c
    ${FW_ROOT}/tests/tests_sd.c
    ${FW_ROOT}/tests/tests_esp.c
    ${FW_ROOT}/tests/tests_usb.c
    ${FW_ROOT}/tests/tests_audio.c
    ${FW_ROOT}/tests/tests_link.c
    ${FW_ROOT}/tests/link_diag.c

    # The link stack: two PIO state machines, the wire protocol and the
    # session layer. Shared verbatim with the core2 firmwares.
    ${FW_ROOT}/common/link_bus.c
    ${FW_ROOT}/common/link_session.c

    # NES/SNES pad reader, from murmnes, moved onto pio2 — pio0 carries
    # the inter-processor link and pio1 the I2S audio.
    ${FW_ROOT}/drivers/nespad/nespad.c

    # PS/2 keyboard and mouse, vendored from cabal by way of frank-quest.
    ${FW_ROOT}/drivers/ps2/ps2.c

    # Analogue VGA out of the HSTX, raw mode. Shares GP12-19 and the two
    # DMA channels with pico_hdmi; only one of the two is ever brought up.
    ${FW_ROOT}/drivers/pico_vga/vga_output.c

    # Software composite PAL/NTSC, taken verbatim from frank-msx's
    # drivers/tv (itself from murmnes). See the compile flags below —
    # both -include shims are load-bearing, not tidiness.
    ${FW_ROOT}/drivers/tv/tv-software.c
    ${FW_ROOT}/drivers/tv/graphics.c
)

# The TV driver's public symbols collide with ours, and its scanline ISR
# calls memset() fifteen times per line at 30 kHz — which on RP2350 is a
# flash-resident memset and thrashes the XIP cache badly enough to
# starve core 0. tv_rename.h fixes the first, tv_mem.h the second. The
# -fno-* flags stop GCC's loop-idiom pass turning the hand-inlined SRAM
# fills back into calls to the very memset tv_mem.h is avoiding.
set_source_files_properties(
    ${FW_ROOT}/drivers/tv/tv-software.c
    ${FW_ROOT}/drivers/tv/graphics.c
    PROPERTIES
    COMPILE_FLAGS
    "-include ${FW_ROOT}/drivers/tv/tv_rename.h -include ${FW_ROOT}/drivers/tv/tv_mem.h -Wno-all -Wno-error -Wno-incompatible-pointer-types -fno-tree-loop-distribute-patterns -fno-builtin-memset -fno-builtin-memcpy"
)

pico_generate_pio_header(frank-test ${FW_ROOT}/common/link_bus.pio)
pico_generate_pio_header(frank-test ${FW_ROOT}/drivers/audio_i2s.pio)
pico_generate_pio_header(frank-test ${FW_ROOT}/drivers/ps2/ps2.pio)
pico_generate_pio_header(frank-test ${FW_ROOT}/common/ws2812.pio)

target_include_directories(frank-test PRIVATE
    ${FW_ROOT}/tests
    ${FW_ROOT}/drivers/nespad
    ${FW_ROOT}/drivers/ps2
    ${FW_ROOT}/drivers/tv
    ${FW_ROOT}/drivers/fatfs
    ${FW_ROOT}/drivers/hdmi_pio
    ${FW_ROOT}/drivers/pcm5122
    ${FW_ROOT}/drivers/tlv320
    ${FW_ROOT}/drivers/sdblock)

# Pairs with set_sys_clock_khz(252000) in main(): clk_hstx = clk_sys/2 =
# 126 MHz, which is what 640x480@60 TMDS needs. ui_video_hstx.c also
# forces it, so this is belt and braces rather than the only guard.
# PLATFORM_Z0 is murmnes' name for the Waveshare PiZero and picks data
# lanes first, clock last, BGR order and non-inverted differential pairs.
# Every other board it supports is the opposite on all four counts, and
# the default is that other arrangement - so vendoring the driver without
# this produced a correctly-opened backend driving the wrong pins in the
# wrong order, which looks exactly like a dead output.
#
# Scoped to the driver's own sources, because only the driver reads it.
#
# HDMI_BASE_PIN and VGA_BASE_PIN used to be set here too, and are now in
# drivers/hdmi_pio/hdmi.h instead: ui/ui_video_pio_hdmi.c and
# ui/ui_video_pio_vga.c compare the detected board's video base against
# them to decide whether to take the board, and they are in a different
# CMake target. A definition scoped to the driver left those two
# comparing against the header's default and taking boards the driver was
# not compiled for.
set_source_files_properties(
    ${FW_ROOT}/drivers/hdmi_pio/hdmi.c
    ${FW_ROOT}/drivers/hdmi_pio/hdmi_scanline.S
    PROPERTIES COMPILE_DEFINITIONS "PLATFORM_Z0=1")

# The VGA half writes `a & b | c` throughout, which is correct and which
# -Wparentheses does not like. Silenced here rather than by adding
# brackets to a vendored file: eight warnings that will never be acted on
# are eight places for a real one to hide, and the alternative is a diff
# against upstream that makes the next update harder to take.
set_source_files_properties(
    ${FW_ROOT}/drivers/hdmi_pio/vga.c
    PROPERTIES COMPILE_FLAGS "-Wno-parentheses")

target_compile_definitions(frank-test PRIVATE
    MODE_HSTX_CLK_DIV=2
    FIRMWARE_VERSION="${FRANK_VERSION}"
)

target_compile_options(frank-test PRIVATE -O2 -Wall -Wno-unused-parameter)


# usbhid is an INTERFACE library whose sources must compile into the
# executable, so it is linked here rather than by frank_ui_video — and
# only when it exists, since UI_INPUT_USB_HID=OFF skips creating it.
if(TARGET usbhid)
    set(_hid usbhid)
endif()

target_link_libraries(frank-test
    frank_core frank_ui frank_ui_video pico_hdmi ${_hid}
    pico_stdlib hardware_pio hardware_dma hardware_pwm hardware_spi hardware_adc)

# frank-sdk's platform (see the top). Not frank_firmware(): the console and
# the output names stay this file's.
target_link_libraries(frank-test frank_platform)
if(UI_INPUT_USB_HID)
    target_compile_definitions(frank-test PRIVATE FRANK_RUNTIME_BOARD=1 FRANK_CONSOLE_USB=0)
else()
    target_compile_definitions(frank-test PRIVATE FRANK_RUNTIME_BOARD=1 FRANK_CONSOLE_USB=1)
endif()
# The stacks: this firmware ran on about 4 KB of main stack (the SDK's in
# SCRATCH_Y) and 2 KB on core 1 (SCRATCH_X), and its SRAM is nearly all
# frame and test buffers - the z0 image, with PIO-USB, does not fit
# frank-sdk's 32 KB + 16 KB. 8 KB and 4 KB, in main RAM, where an overflow
# runs into the heap's spare room rather than into the other core's stack.
frank_linker_script(frank-test STACK_KB 8)
target_compile_definitions(frank-test PRIVATE FRANK_CORE1_STACK=4096)
target_link_options(frank-test PRIVATE -Wl,--wrap=panic -Wl,--print-memory-usage)
# every console reader (the UI's keys, video selection) gets the bytes that
# are not the protocol; ~BOOT~ and ~C cmd~ work wherever keys are read
frank_console_wrap_getchar(frank-test)

# UART only. The USB controller is now a HID *host* so keyboards and mice
# can be tested, and it cannot simultaneously enumerate as a CDC device.
# The cost is real — a board with no UART header broken out gives no log
# over a bare USB cable — and it is the right trade for a rig whose job
# includes testing the input devices.
# UART always. USB CDC only when the HID host is off — the controller is
# one or the other, never both. A board with no debug probe attached has
# no other console, so bring-up builds turn HID off and get the log back.
#
# With the host on PIO-USB the native port is free and carries a CDC
# console after all, but not pico_stdio_usb's: that compiles to nothing
# once TinyUSB's host library is linked. drivers/usbhid/usb_console.c is
# the stdio driver there, and it takes ~BOOT~ for picotool.
pico_enable_stdio_uart(frank-test 1)
if(UI_INPUT_USB_HID)
    pico_enable_stdio_usb(frank-test 0)
else()
    pico_enable_stdio_usb(frank-test 1)
    target_compile_definitions(frank-test PRIVATE
        PICO_STDIO_USB_CONNECTION_WITHOUT_DTR=1
        PICO_STDIO_USB_STDOUT_TIMEOUT_US=20000
        # And make it a *pure* CDC device, which is not the SDK default.
        #
        # The SDK adds a vendor reset interface, so the device enumerates
        # composite with bDeviceClass != 0x02. macOS Sonoma and later then
        # decline to attach AppleUSBCDCACMData, and no /dev/cu.usbmodem*
        # appears at all — the board is plainly there in ioreg as
        # 2E8A:0009 and there is simply nothing to open.
        #
        # Which defeats the entire point of this branch: it exists so a
        # board with no UART header broken out can still be brought up
        # over a bare USB cable. Found on a FRANK Next, whose console UART
        # is on GP46/45 and needs an adapter nobody had to hand.
        PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE=0
        PICO_STDIO_USB_RESET_BOOTSEL_INTERFACE_DISABLE_MASK=0)
endif()

pico_add_extra_outputs(frank-test)

# Bring-up escape hatch: open HDMI directly, skipping video selection.
# Off unless asked for; see app/main.c.
if(FRANK_FORCE_BOARD)
    target_compile_definitions(frank-test PRIVATE FRANK_FORCE_BOARD=${FRANK_FORCE_BOARD})
endif()

if(FRANK_FORCE_VIDEO)
    target_compile_definitions(frank-test PRIVATE FRANK_FORCE_VIDEO=${FRANK_FORCE_VIDEO})
endif()

# Bring-up: hold the boot until a USB console attaches, so the log of an
# early failure is not lost before the host enumerates. Milliseconds.
if(FRANK_CONSOLE_WAIT)
    target_compile_definitions(frank-test PRIVATE
        PICO_STDIO_USB_CONNECT_WAIT_TIMEOUT_MS=${FRANK_CONSOLE_WAIT})
endif()

# Bring-up: print every pin's idle classification, for writing a new
# board's signature from measurement rather than from guesswork.
if(FRANK_DUMP_PINSIG)
    target_compile_definitions(frank-test PRIVATE FRANK_DUMP_PINSIG=1)
endif()

# Bring-up: force the video pin base, and with it which HDMI backend
# takes the board, without waiting on detection.
if(FRANK_VIDEO_BASE)
    target_compile_definitions(frank-test PRIVATE FRANK_VIDEO_BASE=${FRANK_VIDEO_BASE})
endif()

# Bring-up: skip reading the settings sector at start-up.
#
# settings_load() re-enters XIP through the bootrom, which is the most
# fragile thing this firmware does at a raised clock. Skipping it splits
# "this board cannot hold this clock" from "this firmware cannot start at
# this clock" in one flash. Off in every shipped image; the board then
# forgets its stored console preference, which is the point.
if(FRANK_SKIP_SETTINGS)
    target_compile_definitions(frank-test PRIVATE FRANK_SKIP_SETTINGS=1)
endif()
