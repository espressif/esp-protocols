/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#include <string.h>
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "mdns_test_clock.h"
#include "mdns_netif_test.h"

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

esp_netif_t *esp_netif_get_handle_from_ifkey(const char *if_key)
{
    return (esp_netif_t*)1;
}

#define TEST_NETIF_IP4_MAX 4

static struct {
    esp_netif_t *netif;
    uint32_t ip4;
} s_netif_ip4[TEST_NETIF_IP4_MAX];

bool mdns_test_netif_set_ip4(esp_netif_t *esp_netif, uint32_t ip4)
{
    for (size_t i = 0; i < TEST_NETIF_IP4_MAX; i++) {
        if (s_netif_ip4[i].netif == NULL || s_netif_ip4[i].netif == esp_netif) {
            s_netif_ip4[i].netif = esp_netif;
            s_netif_ip4[i].ip4 = ip4;
            return true;
        }
    }
    return false;
}

void mdns_test_netif_clear_ip4(void)
{
    memset(s_netif_ip4, 0, sizeof(s_netif_ip4));
}

esp_err_t esp_netif_get_ip_info(esp_netif_t *esp_netif, esp_netif_ip_info_t *ip_info)
{
    for (size_t i = 0; i < TEST_NETIF_IP4_MAX; i++) {
        if (s_netif_ip4[i].netif != NULL && s_netif_ip4[i].netif == esp_netif) {
            ip_info->ip.addr = s_netif_ip4[i].ip4;
            ip_info->netmask.addr = 0xFFFFFF00; // 255.255.255.0
            ip_info->gw.addr = 0;
            return ESP_OK;
        }
    }
    ip_info->ip.addr = 0xC0A80164;      // 192.168.1.100
    ip_info->netmask.addr = 0xFFFFFF00; // 255.255.255.0
    ip_info->gw.addr = 0xC0A80101;      // 192.168.1.1
    return ESP_OK;
}

#define TEST_NETIF_IP6_MAX 4

static struct {
    esp_netif_t *netif;
    esp_ip6_addr_t link_local;
    esp_ip6_addr_t global;
} s_netif_ip6[TEST_NETIF_IP6_MAX];

bool mdns_test_netif_set_ip6(esp_netif_t *esp_netif, const esp_ip6_addr_t *link_local, const esp_ip6_addr_t *global)
{
    for (size_t i = 0; i < TEST_NETIF_IP6_MAX; i++) {
        if (s_netif_ip6[i].netif == NULL || s_netif_ip6[i].netif == esp_netif) {
            s_netif_ip6[i].netif = esp_netif;
            s_netif_ip6[i].link_local = *link_local;
            s_netif_ip6[i].global = *global;
            return true;
        }
    }
    return false;
}

void mdns_test_netif_clear_ip6(void)
{
    memset(s_netif_ip6, 0, sizeof(s_netif_ip6));
}

static int find_netif_ip6(esp_netif_t *esp_netif)
{
    for (int i = 0; i < TEST_NETIF_IP6_MAX; i++) {
        if (s_netif_ip6[i].netif != NULL && s_netif_ip6[i].netif == esp_netif) {
            return i;
        }
    }
    return -1;
}

esp_err_t esp_netif_get_ip6_linklocal(esp_netif_t *esp_netif, esp_ip6_addr_t *if_ip6)
{
    int i = find_netif_ip6(esp_netif);
    if (i >= 0) {
        *if_ip6 = s_netif_ip6[i].link_local;
        return ESP_OK;
    }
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
    int i = find_netif_ip6(esp_netif);
    if (i >= 0) {
        if_ip6[0] = s_netif_ip6[i].link_local;
        if_ip6[1] = s_netif_ip6[i].global;
        return 2;
    }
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
