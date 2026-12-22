/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

// The Wi-Fi events that mdns_netif.c handles when a Wi-Fi interface is predefined
#include "esp_event.h"

ESP_EVENT_DECLARE_BASE(WIFI_EVENT);

enum {
    WIFI_EVENT_STA_CONNECTED,
    WIFI_EVENT_STA_DISCONNECTED,
    WIFI_EVENT_AP_START,
    WIFI_EVENT_AP_STOP,
};
