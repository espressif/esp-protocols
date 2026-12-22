/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include "esp_netif_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Set the netif that esp_netif_get_handle_from_ifkey() finds, or NULL if there is none
 */
void mdns_test_set_ifkey_netif(esp_netif_t *esp_netif);

#ifdef __cplusplus
}
#endif
