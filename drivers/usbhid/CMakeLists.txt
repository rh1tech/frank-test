#
# frank-msx — fMSX for RP2350
#
# Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
# https://github.com/rh1tech/frank-msx
# SPDX-License-Identifier: GPL-3.0-or-later
#

# USB HID Driver for DOOM on RP2350
# Provides keyboard and mouse input via USB Host
#
# SPDX-License-Identifier: MIT

add_library(usbhid INTERFACE)

# Check if USB HID is enabled
if(USB_HID_ENABLED)
    message(STATUS "USB HID Host enabled")
    message(STATUS "  NOTE: USB CDC stdio will be DISABLED when USB HID is enabled!")
    
    # Add the actual source files when enabled
    target_sources(usbhid INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}/hid_app.c
        ${CMAKE_CURRENT_LIST_DIR}/xinput_host.c
        ${CMAKE_CURRENT_LIST_DIR}/usbhid_wrapper.c
    )

    # Expose both this dir (tusb_config.h + usbhid.h) and the parent dir
    # (usbhid_wrapper.h — also the stubbed header when USB_HID is off).
    target_include_directories(usbhid INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}
        ${CMAKE_CURRENT_LIST_DIR}/..
    )

    target_compile_definitions(usbhid INTERFACE
        USB_HID_ENABLED=1
    )
    
    # Link TinyUSB Host
    target_link_libraries(usbhid INTERFACE
        tinyusb_host
        tinyusb_board
    )
    
    # The host on a PIO-USB port rather than the native one (FRANK Z0's
    # J7). From murm386 and murmheretic: Pico-PIO-USB, frank-sdk's copy
    # (drivers/input/pio_usb: the one its TinyUSB's hub support needs),
    # which TinyUSB's family script turns into
    # tinyusb_pico_pio_usb because PICO_PIO_USB_PATH was set before
    # pico_sdk_init() - see app/CMakeLists.txt.
    if(USB_HID_PIO_USB)
        message(STATUS "USB HID host on PIO-USB, D+ GPIO${USB_HID_PIO_DP_PIN}")
        # One root port and 24 endpoints (murm386): a hub, a composite
        # keyboard, a mouse and a pad, each with its control endpoint.
        target_compile_definitions(usbhid INTERFACE
            CFG_TUH_RPI_PIO_USB=1
            PIO_USB_DP_PIN=${USB_HID_PIO_DP_PIN}
            # TinyUSB 0.21's rp2040 family.c reads the D+ pin under this
            # name whenever the PIO-USB host is on
            PICO_DEFAULT_PIO_USB_DP_PIN=${USB_HID_PIO_DP_PIN}
            PIO_USB_PIO=${USB_HID_PIO_NUM}
            PIO_USB_DMA_CH=${USB_HID_PIO_DMA_CH}
            PIO_USB_ROOT_PORT_CNT=1
            PIO_USB_EP_POOL_CNT=24
        )
        target_link_libraries(usbhid INTERFACE tinyusb_pico_pio_usb)
        # The native port is free, so the CDC console runs there: a TinyUSB
        # device next to the PIO-USB host. pico_stdio_usb cannot do it - it
        # compiles to nothing once the host library is linked.
        message(STATUS "  USB CDC console on the native USB port")
        target_sources(usbhid INTERFACE ${CMAKE_CURRENT_LIST_DIR}/usb_console.c)
        target_compile_definitions(usbhid INTERFACE USB_CDC_CONSOLE=1)
        target_link_libraries(usbhid INTERFACE tinyusb_device pico_unique_id)
    endif()
else()
    message(STATUS "USB HID Host disabled (use -DUSB_HID_ENABLED=1 to enable)")
    message(STATUS "  USB CDC stdio remains available for debug output")
    # Stub functions are provided inline in drivers/usbhid_wrapper.h
    # Do NOT include the usbhid directory to avoid tusb_config conflicts
endif()
