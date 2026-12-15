/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "mdns_private.h"

#ifdef __cplusplus
extern "C" {
#endif

void mdns_test_tx_capture_clear(void);
const uint8_t *mdns_test_tx_capture_data(void);
size_t mdns_test_tx_capture_len(void);
size_t mdns_test_tx_capture_count(void);

/**
 * @brief  Select how the networking stub reports interface readiness
 *
 * With tracking off (the default), every interface is ready. With tracking on, an interface is
 * ready only between mdns_priv_if_init() and mdns_priv_if_deinit(). Each call resets the readiness,
 * the init and deinit counts, the recorded deinit netifs and the init failure.
 */
void mdns_test_networking_track_ready(bool track);

/**
 * @brief  Number of successful mdns_priv_if_init() calls for an interface since the last
 *         mdns_test_networking_track_ready()
 */
size_t mdns_test_networking_init_count(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol);

/**
 * @brief  Number of mdns_priv_if_deinit() calls for an interface since the last
 *         mdns_test_networking_track_ready()
 */
size_t mdns_test_networking_deinit_count(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol);

/**
 * @brief  Make mdns_priv_if_init() fail, leaving the interface not ready
 *
 * A failed call joins nothing, so it is not counted. mdns_test_networking_track_ready() clears
 * the failure.
 */
void mdns_test_networking_fail_init(bool fail);

/**
 * @brief  Netif of an interface at its last mdns_priv_if_deinit() call since the last
 *         mdns_test_networking_track_ready()
 *
 * The stub records the netif only with tracking on. The function returns NULL if
 * mdns_priv_if_deinit() was not called for the interface.
 */
esp_netif_t *mdns_test_networking_deinit_netif(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol);

/**
 * @brief  Readiness of a protocol on every interface while tracking is off (default: ready)
 */
void mdns_test_set_if_ready(mdns_ip_protocol_t ip_protocol, bool ready);
void mdns_test_set_ip4_addr(uint32_t addr);
void mdns_test_set_ip6_count(int count);
void mdns_test_set_ip6_linklocal(bool has_linklocal);

#ifdef __cplusplus
}
#endif
