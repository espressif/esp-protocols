/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "mdns_networking.h"
#include "mdns_mem_caps.h"
#include "mdns_netif.h"
#include "mdns_service.h"
#include "mdns_networking_test.h"

struct pbuf  {
    void *payload;
    size_t len;
};

static uint8_t s_tx_capture[MDNS_MAX_PACKET_SIZE];
static size_t s_tx_capture_len;
static size_t s_tx_capture_count;

void mdns_test_tx_capture_clear(void)
{
    s_tx_capture_len = 0;
    s_tx_capture_count = 0;
    memset(s_tx_capture, 0, sizeof(s_tx_capture));
}

const uint8_t *mdns_test_tx_capture_data(void)
{
    return s_tx_capture;
}

size_t mdns_test_tx_capture_len(void)
{
    return s_tx_capture_len;
}

size_t mdns_test_tx_capture_count(void)
{
    return s_tx_capture_count;
}

static bool s_track_ready;
static bool s_ready[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX];
static size_t s_init_count[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX];
static size_t s_deinit_count[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX];
static bool s_fail_init;
static esp_netif_t *s_deinit_netif[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX];

void mdns_test_networking_track_ready(bool track)
{
    s_track_ready = track;
    memset(s_ready, 0, sizeof(s_ready));
    memset(s_init_count, 0, sizeof(s_init_count));
    memset(s_deinit_count, 0, sizeof(s_deinit_count));
    s_fail_init = false;
    memset(s_deinit_netif, 0, sizeof(s_deinit_netif));
}

size_t mdns_test_networking_init_count(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol)
{
    return s_init_count[tcpip_if][ip_protocol];
}

size_t mdns_test_networking_deinit_count(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol)
{
    return s_deinit_count[tcpip_if][ip_protocol];
}

void mdns_test_networking_fail_init(bool fail)
{
    s_fail_init = fail;
}

esp_netif_t *mdns_test_networking_deinit_netif(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol)
{
    return s_deinit_netif[tcpip_if][ip_protocol];
}

static bool s_if_ready[MDNS_IP_PROTOCOL_MAX] = { true, true }; // Default to ready for testing

void mdns_test_set_if_ready(mdns_ip_protocol_t ip_protocol, bool ready)
{
    s_if_ready[ip_protocol] = ready;
}

bool mdns_priv_if_ready(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol)
{
    if (s_track_ready) {
        return s_ready[tcpip_if][ip_protocol];
    }
    return s_if_ready[ip_protocol];
}

esp_err_t mdns_priv_if_init(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol)
{
    if (s_fail_init) {
        return ESP_FAIL;
    }
    s_init_count[tcpip_if][ip_protocol]++;
    s_ready[tcpip_if][ip_protocol] = true;
    return ESP_OK;
}

esp_err_t mdns_priv_if_deinit(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol)
{
    if (s_track_ready) {
        s_deinit_netif[tcpip_if][ip_protocol] = mdns_priv_get_esp_netif(tcpip_if);
    }
    s_deinit_count[tcpip_if][ip_protocol]++;
    s_ready[tcpip_if][ip_protocol] = false;
    return ESP_OK;
}

size_t mdns_priv_if_write(mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol, const esp_ip_addr_t *ip, uint16_t port, uint8_t *data, size_t len)
{
    if (data != NULL && len > 0 && len <= sizeof(s_tx_capture)) {
        memcpy(s_tx_capture, data, len);
        s_tx_capture_len = len;
        s_tx_capture_count++;
    }
    return len; // Return the input length as if all data was sent successfully
}

void *mdns_priv_get_packet_data(mdns_rx_packet_t *packet)
{
    return packet->pb->payload;
}

size_t mdns_priv_get_packet_len(mdns_rx_packet_t *packet)
{
    return packet->pb->len;
}

void mdns_priv_packet_free(mdns_rx_packet_t *packet)
{
    mdns_mem_free(packet->pb->payload);
    mdns_mem_free(packet->pb);
    mdns_mem_free(packet);
}

esp_err_t mdns_packet_push(esp_ip_addr_t *addr, int port, mdns_if_t tcpip_if, uint8_t*data, size_t len)
{
    // Allocate the packet structure and pass it to the mdns main engine
    mdns_rx_packet_t *packet = (mdns_rx_packet_t *) mdns_mem_calloc(1, sizeof(mdns_rx_packet_t));
    struct pbuf *packet_pbuf = mdns_mem_calloc(1, sizeof(struct pbuf));
    uint8_t *buf = mdns_mem_malloc(len);
    if (packet == NULL || packet_pbuf == NULL || buf == NULL) {
        mdns_mem_free(buf);
        mdns_mem_free(packet_pbuf);
        mdns_mem_free(packet);
        return ESP_ERR_NO_MEM;
    }
    memcpy(buf, data, len);
    packet_pbuf->payload = buf;
    packet_pbuf->len = len;
    packet->tcpip_if = tcpip_if;
    packet->pb = packet_pbuf;
    packet->src_port = port;
    memcpy(&packet->src, addr, sizeof(esp_ip_addr_t));
    memset(&packet->dest, 0, sizeof(esp_ip_addr_t));
    packet->multicast = 1;
    packet->dest.type = packet->src.type;
    packet->ip_protocol = packet->src.type == ESP_IPADDR_TYPE_V4 ? MDNS_IP_PROTOCOL_V4 : MDNS_IP_PROTOCOL_V6;
    mdns_action_t *action = (mdns_action_t *)mdns_mem_malloc(sizeof(mdns_action_t));
    if (!action) {
        return ESP_ERR_NO_MEM;
    }

    action->type = ACTION_RX_HANDLE;
    action->data.rx_handle.packet = packet;
    if (!mdns_priv_queue_action(action)) {
        mdns_mem_free(action);
        mdns_mem_free(packet->pb->payload);
        mdns_mem_free(packet->pb);
        mdns_mem_free(packet);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
