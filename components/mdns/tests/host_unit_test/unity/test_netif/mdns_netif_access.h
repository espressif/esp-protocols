/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include "mdns_private.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Pair two interfaces, as the predefined STA and ETH interfaces are paired
 *
 * See mdns_priv_netif_get_other_interface().
 */
void mdns_test_netif_pair(mdns_if_t if_a, mdns_if_t if_b);

/**
 * @brief  Remove all pairs of interfaces
 */
void mdns_test_netif_unpair_all(void);

#ifdef __cplusplus
}
#endif
