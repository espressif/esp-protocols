/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

void mdns_test_tx_capture_clear(void);
const uint8_t *mdns_test_tx_capture_data(void);
size_t mdns_test_tx_capture_len(void);
size_t mdns_test_tx_capture_count(void);
void mdns_test_set_if_ready(mdns_ip_protocol_t ip_protocol, bool ready);
void mdns_test_set_ip4_addr(uint32_t addr);
void mdns_test_set_ip6_count(int count);
void mdns_test_set_ip6_linklocal(bool has_linklocal);
