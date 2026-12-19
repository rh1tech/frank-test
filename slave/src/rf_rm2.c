/*
 * FRANK universal test firmware
 *
 * Copyright (c) 2026 Mikhail Matveev <xtreme@rh1.tech>
 * https://github.com/rh1tech/frank-test
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

/*
 * rf_rm2.c — FRANK Next rev B's RM2, from the slave that owns it.
 *
 * The module is a CYW43439 on the slave's GP26-29, so only the slave can
 * reach it and the master asks over the link (LINK_OP_RF). This brings it
 * up once at boot, before the link: load the firmware, read the MAC,
 * then scan. A MAC proves the SPI bus and the module's power; a scan
 * that finds networks proves the radio and the antenna. An empty scan is
 * not a failure - a bench with no access point in range is not a faulty
 * board - so the row reports the count and leaves the verdict to that.
 */

#include "rf_rm2.h"

#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

#include <stdio.h>
#include <string.h>

/* A full scan visits every channel; four seconds covers it with room. */
#define RF_SCAN_MS 4000u

static link_rf_result_t *s_out;

static int on_scan(void *env, const cyw43_ev_scan_result_t *r) {
    (void)env;
    if (!r || !s_out) return 0;
    if (s_out->networks < 255) s_out->networks++;
    if (s_out->best_rssi == 0 || r->rssi > s_out->best_rssi)
        s_out->best_rssi = r->rssi;
    return 0;
}

void rf_rm2_run(link_rf_result_t *out) {
    memset(out, 0, sizeof(*out));

    if (cyw43_arch_init()) {
        out->status = LINK_RF_INIT_FAILED;
        printf("rf: RM2 init failed\n");
        return;
    }
    cyw43_arch_enable_sta_mode();
    cyw43_wifi_get_mac(&cyw43_state, CYW43_ITF_STA, out->mac);
    printf("rf: RM2 up, MAC %02X:%02X:%02X:%02X:%02X:%02X\n",
           out->mac[0], out->mac[1], out->mac[2],
           out->mac[3], out->mac[4], out->mac[5]);

    s_out = out;
    cyw43_wifi_scan_options_t opts;
    memset(&opts, 0, sizeof(opts));
    const absolute_time_t t0 = get_absolute_time();
    if (cyw43_wifi_scan(&cyw43_state, &opts, NULL, on_scan) != 0) {
        out->status = LINK_RF_SCAN_FAILED;
        printf("rf: scan would not start\n");
        s_out = NULL;
        return;
    }
    const absolute_time_t deadline = make_timeout_time_ms(RF_SCAN_MS);
    while (cyw43_wifi_scan_active(&cyw43_state) &&
           absolute_time_diff_us(get_absolute_time(), deadline) > 0)
        sleep_ms(20);
    s_out = NULL;

    out->scan_ms = (uint16_t)(absolute_time_diff_us(t0, get_absolute_time()) / 1000);
    out->status  = LINK_RF_OK;
    printf("rf: scan %u ms, %u network(s), best %d dBm\n",
           (unsigned)out->scan_ms, (unsigned)out->networks, (int)out->best_rssi);
}
