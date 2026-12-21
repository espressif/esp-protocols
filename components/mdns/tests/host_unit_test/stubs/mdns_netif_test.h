/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Set the IPv4 address that esp_netif_get_ip_info() reports for a netif
 *
 * Netifs without an address set here report the default address 192.168.1.100.
 *
 * @param  esp_netif  Netif handle
 * @param  ip4        IPv4 address in network byte order
 * @return true if the address was set, false if the stub table is full
 */
bool mdns_test_netif_set_ip4(esp_netif_t *esp_netif, uint32_t ip4);

/**
 * @brief  Remove all addresses set by mdns_test_netif_set_ip4()
 */
void mdns_test_netif_clear_ip4(void);

/**
 * @brief  Set the IPv6 addresses that the esp_netif stub reports for a netif
 *
 * esp_netif_get_ip6_linklocal() reports the link-local address, esp_netif_get_all_ip6() both
 * addresses. Netifs without addresses set here report the default address fe80::1.
 *
 * @param  esp_netif   Netif handle
 * @param  link_local  Link-local address
 * @param  global      Global address
 * @return true if the addresses were set, false if the stub table is full
 */
bool mdns_test_netif_set_ip6(esp_netif_t *esp_netif, const esp_ip6_addr_t *link_local, const esp_ip6_addr_t *global);

/**
 * @brief  Remove all addresses set by mdns_test_netif_set_ip6()
 */
void mdns_test_netif_clear_ip6(void);

#ifdef __cplusplus
}
#endif
