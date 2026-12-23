/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
// The host build has no predefined netifs, so no interfaces are paired as duplicates. Build
// mdns_netif.c in this file to let the tests pair two slots, as for the predefined STA and ETH.
#include "mdns_netif.c"
#include "mdns_netif_access.h"

void mdns_test_netif_pair(mdns_if_t if_a, mdns_if_t if_b)
{
    s_esp_netifs[if_a].duplicate = if_b;
    s_esp_netifs[if_b].duplicate = if_a;
}

void mdns_test_netif_unpair_all(void)
{
    for (mdns_if_t i = 0; i < MDNS_MAX_INTERFACES; i++) {
        s_esp_netifs[i].duplicate = MDNS_MAX_INTERFACES;
    }
}
