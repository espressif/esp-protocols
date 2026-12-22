/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_test.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "mdns_test_clock.h"

static int64_t s_clock_us = 0;

void mdns_test_clock_reset(void)
{
    s_clock_us = 0;
}

bool mdns_test_clock_advance_us(int64_t delta_us)
{
    if (delta_us < 0 || delta_us > INT64_MAX - s_clock_us) {
        return false;
    }

    s_clock_us += delta_us;
    return true;
}

void esp_log(esp_log_config_t config, const char* tag, const char* format, ...)
{}

uint32_t esp_log_timestamp(void)
{
    return 0;
}

uint32_t esp_get_free_heap_size(void)
{
    return 0;
}

ESP_EVENT_DEFINE_BASE(IP_EVENT);
ESP_EVENT_DEFINE_BASE(WIFI_EVENT);

esp_err_t esp_event_handler_register(esp_event_base_t event_base, int32_t event_id, esp_event_handler_t event_handler, void *event_handler_arg)
{
    return ESP_OK;
}

esp_err_t esp_event_handler_unregister(esp_event_base_t event_base, int32_t event_id, esp_event_handler_t event_handler)
{
    return ESP_OK;
}

static esp_netif_t *s_ifkey_netif = (esp_netif_t *)1;

void mdns_test_set_ifkey_netif(esp_netif_t *esp_netif)
{
    s_ifkey_netif = esp_netif;
}

esp_netif_t *esp_netif_get_handle_from_ifkey(const char *if_key)
{
    return s_ifkey_netif;
}

esp_err_t esp_netif_dhcpc_get_status(esp_netif_t *esp_netif, esp_netif_dhcp_status_t *status)
{
    *status = ESP_NETIF_DHCP_STARTED;
    return ESP_OK;
}

esp_err_t esp_netif_get_ip_info(esp_netif_t *esp_netif, esp_netif_ip_info_t *ip_info)
{
    ip_info->ip.addr = 0xC0A80164;      // 192.168.1.100
    ip_info->netmask.addr = 0xFFFFFF00; // 255.255.255.0
    ip_info->gw.addr = 0xC0A80101;      // 192.168.1.1
    return ESP_OK;
}

esp_err_t esp_netif_get_ip6_linklocal(esp_netif_t *esp_netif, esp_ip6_addr_t *if_ip6)
{
    if_ip6->addr[0] = 0xFE80;
    if_ip6->addr[1] = 0x0000;
    if_ip6->addr[2] = 0x0000;
    if_ip6->addr[3] = 0x0001;
    return ESP_OK;
}

int esp_netif_get_netif_impl_index(esp_netif_t *esp_netif)
{
    return esp_netif ? 2 : -1;
}

uint32_t esp_random(void)
{
    return 0;
}

TickType_t xTaskGetTickCount(void)
{
    return (TickType_t)(s_clock_us / 1000 / portTICK_PERIOD_MS);
}

int esp_netif_get_all_ip6(esp_netif_t *esp_netif, esp_ip6_addr_t if_ip6[])
{
    if_ip6[0].addr[0] = 0xFE80;
    if_ip6[0].addr[1] = 0x0000;
    if_ip6[0].addr[2] = 0x0000;
    if_ip6[0].addr[3] = 0x0001;
    return 1;
}


BaseType_t xSemaphoreGive(QueueHandle_t xQueue)
{
    return pdPASS;
}

BaseType_t xSemaphoreTake(QueueHandle_t xQueue, TickType_t xTicksToWait)
{
    return pdPASS;
}

QueueHandle_t xSemaphoreCreateBinary(void)
{
    return (QueueHandle_t)1;
}

void vQueueDelete(QueueHandle_t xQueue)
{
}

int64_t esp_timer_get_time(void)
{
    return s_clock_us;
}
