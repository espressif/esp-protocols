/*
 * SPDX-FileCopyrightText: 2026-2027 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "create_test_packet.h"
#include "mdns.h"
#include "mdns_browser.h"
#include "mdns_cache.h"
#include "mdns_mem_caps.h"
#include "mdns_netif.h"
#include "mdns_networking_test.h"
#include "mdns_private.h"
#include "mdns_send.h"
#include "mdns_test_clock.h"
#include "esp_timer.h"
#include "mock_mdns_pcb.h"
#include "unity.h"
#include "unity_main.h"

#define INSTANCE    "cached-service"
#define SERVICE     "_cachetest"
#define PROTO       "_tcp"
#define HOSTNAME    "cache-host"
#define PORT        8080
#define TTL         120
#define SUBTYPE     "alpha"

// init_responder() advertises OWN_INSTANCE._http._tcp
#define ADVERTISED_SERVICE  "_http"
#define OWN_INSTANCE        "inst1"
#define PEER_INSTANCE       "peer-service"

#define TXT_VAL     "value"
#define TXT_VAL_LEN 5

static uint8_t s_netif_storage;
static const mdns_txt_linked_item_t s_txt = {
    .key = "key",
    .value = TXT_VAL,
    .value_len = TXT_VAL_LEN,
    .next = NULL,
};
static const esp_ip_addr_t s_addr = ESP_IP4ADDR_INIT(192, 168, 1, 100);

static size_t s_notify_calls;
static uint32_t s_last_ttl;
static size_t s_subtype_calls;
static uint32_t s_subtype_ttl;
static size_t s_ptr_calls;
static char s_ptr_instance[MDNS_NAME_BUF_LEN];

static esp_netif_t *test_netif(void)
{
    return (esp_netif_t *)&s_netif_storage;
}

static void assert_browse_result(const mdns_result_t *result)
{
    // Results belong to the browser and are only valid during this callback.
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_NULL(result->next);
    TEST_ASSERT_EQUAL_PTR(test_netif(), result->esp_netif);
    TEST_ASSERT_EQUAL(MDNS_IP_PROTOCOL_V4, result->ip_protocol);
    TEST_ASSERT_EQUAL_STRING(INSTANCE, result->instance_name);
    TEST_ASSERT_EQUAL_STRING(SERVICE, result->service_type);
    TEST_ASSERT_EQUAL_STRING(PROTO, result->proto);
    TEST_ASSERT_EQUAL_STRING(HOSTNAME, result->hostname);
    TEST_ASSERT_EQUAL_UINT16(PORT, result->port);
    TEST_ASSERT_NOT_NULL(result->txt);
    TEST_ASSERT_EQUAL_UINT8(TXT_VAL_LEN, result->txt_value_len[0]);
    TEST_ASSERT_EQUAL_size_t(1, result->txt_count);
    TEST_ASSERT_NOT_NULL(result->addr);
    TEST_ASSERT_EQUAL(ESP_IPADDR_TYPE_V4, result->addr->addr.type);
    TEST_ASSERT_EQUAL_UINT32(s_addr.u_addr.ip4.addr, result->addr->addr.u_addr.ip4.addr);
}

static void browse_callback(mdns_result_t *result)
{
    assert_browse_result(result);
    TEST_ASSERT_NULL(result->subtype);
    s_notify_calls++;
    s_last_ttl = result->ttl;
}

static void subtype_callback(mdns_result_t *result)
{
    assert_browse_result(result);
    TEST_ASSERT_EQUAL_STRING(SUBTYPE, result->subtype);
    s_subtype_calls++;
    s_subtype_ttl = result->ttl;
}

static void ptr_callback(mdns_result_t *result)
{
    TEST_ASSERT_NOT_NULL(result);
    s_ptr_calls++;
    snprintf(s_ptr_instance, sizeof(s_ptr_instance), "%s", result->instance_name ? result->instance_name : "");
}

static void unexpected_callback(mdns_result_t *result)
{
    (void)result;
    TEST_FAIL_MESSAGE("A non-matching browse received a notification");
}

static mdns_txt_linked_item_t *clone_txt(const mdns_txt_linked_item_t *src_txt)
{
    mdns_txt_linked_item_t *item = mdns_mem_calloc(1, sizeof(mdns_txt_linked_item_t));
    TEST_ASSERT_NOT_NULL(item);

    item->key = mdns_mem_strdup(src_txt->key);
    TEST_ASSERT_NOT_NULL(item->key);

    item->value_len = src_txt->value_len;

    if (src_txt->value_len > 0) {
        item->value = mdns_mem_malloc(src_txt->value_len);
        TEST_ASSERT_NOT_NULL(item->value);
        memcpy(item->value, src_txt->value, src_txt->value_len);
    }

    return item;
}

static void cache_service_details(void)
{
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_srv(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                       HOSTNAME, INSTANCE, SERVICE, PROTO,
                                                                       0, 0, PORT, TTL));
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_txt(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                       INSTANCE, SERVICE, PROTO, clone_txt(&s_txt), TTL));
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_addr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                        HOSTNAME, &s_addr, TTL));
}

static void cache_service(void)
{
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_ptr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                       INSTANCE, SERVICE, PROTO, NULL, TTL));
    cache_service_details();
}

void mdns_test_set_up(void)
{
    mdns_priv_browse_free();
    mdns_priv_cache_clear();
    s_notify_calls = 0;
    s_last_ttl = 0;
    s_subtype_calls = 0;
    s_subtype_ttl = 0;
    s_ptr_calls = 0;
    s_ptr_instance[0] = '\0';
}

void mdns_test_tear_down(void)
{
    mdns_priv_browse_free();
    mdns_priv_cache_clear();
    mdns_priv_pcb_is_inited_IgnoreAndReturn(false);
}

void setup_cmock(void)
{
    mdns_priv_probe_all_pcbs_CMockIgnore();
    mdns_priv_pcb_announce_CMockIgnore();
    mdns_priv_pcb_send_bye_service_CMockIgnore();
    mdns_priv_pcb_check_probing_services_CMockIgnore();
    mdns_priv_pcb_is_after_probing_IgnoreAndReturn(true);
    mdns_priv_pcb_is_inited_IgnoreAndReturn(false);
}

static void test_browse_add_delete_sequence(void)
{
    const char *other_service = "_other";

    // Register A and reject an immediate duplicate.
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, browse_callback));
    TEST_ASSERT_TRUE(mdns_priv_browse_has_service(NULL, SERVICE, PROTO, MDNS_CACHE_RECORD_PTR));

    TEST_ASSERT_NULL(mdns_browse_new(SERVICE, PROTO, browse_callback));
    TEST_ASSERT_TRUE(mdns_priv_browse_has_service(NULL, SERVICE, PROTO, MDNS_CACHE_RECORD_PTR));

    // Register B without affecting A.
    TEST_ASSERT_NOT_NULL(mdns_browse_new(other_service, PROTO, unexpected_callback));
    TEST_ASSERT_TRUE(mdns_priv_browse_has_service(NULL, SERVICE, PROTO, MDNS_CACHE_RECORD_PTR));
    TEST_ASSERT_TRUE(mdns_priv_browse_has_service(NULL, other_service, PROTO, MDNS_CACHE_RECORD_PTR));

    // Delete A. B remains registered, and deleting A again must fail.
    TEST_ASSERT_EQUAL(ESP_OK, mdns_browse_delete(SERVICE, PROTO));
    TEST_ASSERT_FALSE(mdns_priv_browse_has_service(NULL, SERVICE, PROTO, MDNS_CACHE_RECORD_PTR));
    TEST_ASSERT_TRUE(mdns_priv_browse_has_service(NULL, other_service, PROTO, MDNS_CACHE_RECORD_PTR));

    TEST_ASSERT_EQUAL(ESP_FAIL, mdns_browse_delete(SERVICE, PROTO));

    // A can be registered again immediately after deletion.
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, browse_callback));
    TEST_ASSERT_TRUE(mdns_priv_browse_has_service(NULL, SERVICE, PROTO, MDNS_CACHE_RECORD_PTR));
    TEST_ASSERT_TRUE(mdns_priv_browse_has_service(NULL, other_service, PROTO, MDNS_CACHE_RECORD_PTR));

    TEST_ASSERT_EQUAL(ESP_OK, mdns_browse_delete(SERVICE, PROTO));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_browse_delete(other_service, PROTO));
    TEST_ASSERT_FALSE(mdns_priv_browse_has_service(NULL, SERVICE, PROTO, MDNS_CACHE_RECORD_PTR));
    TEST_ASSERT_FALSE(mdns_priv_browse_has_service(NULL, other_service, PROTO, MDNS_CACHE_RECORD_PTR));
}

static void test_browse_cached_result_and_delete(void)
{
    // Consume pending updates before registering the browse.
    // The initial callback must come from replaying the cache on browse start.
    cache_service();
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(0, s_notify_calls);

    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, browse_callback));
    TEST_ASSERT_EQUAL_size_t(1, s_notify_calls);
    TEST_ASSERT_EQUAL_UINT32(TTL, s_last_ttl);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_browse_delete(SERVICE, PROTO));
    TEST_ASSERT_FALSE(mdns_priv_browse_has_service(NULL, SERVICE, PROTO, MDNS_CACHE_RECORD_PTR));

    // Further cache changes must not call the deleted browse notifier.
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_srv(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                       HOSTNAME, INSTANCE, SERVICE, PROTO,
                                                                       0, 0, PORT + 1, TTL));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(1, s_notify_calls);
}

static void test_browse_matches_service_and_requires_ptr(void)
{
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, browse_callback));
    TEST_ASSERT_NOT_NULL(mdns_browse_new("_other", PROTO, unexpected_callback));
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, "_udp", unexpected_callback));

    // SRV, TXT and addresses alone do not establish a browse result.
    cache_service_details();
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(0, s_notify_calls);

    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_ptr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                       INSTANCE, SERVICE, PROTO, NULL, TTL));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(1, s_notify_calls);
    TEST_ASSERT_EQUAL_UINT32(TTL, s_last_ttl);
}

static void test_browse_goodbye_and_rediscovery(void)
{
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, browse_callback));

    cache_service();
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(1, s_notify_calls);
    TEST_ASSERT_EQUAL_UINT32(TTL, s_last_ttl);

    // Cache goodbye should notify the browse.
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_ptr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                       INSTANCE, SERVICE, PROTO, NULL, 0));
    mdns_priv_cache_remove_expired_records(esp_timer_get_time());
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(2, s_notify_calls);
    TEST_ASSERT_EQUAL_UINT32(0, s_last_ttl);

    // The same browse remains active and can discover the service again.
    cache_service();
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(3, s_notify_calls);
    TEST_ASSERT_EQUAL_UINT32(TTL, s_last_ttl);
}

static void test_browse_subtype_update_filtering(void)
{
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, browse_callback));
    TEST_ASSERT_NOT_NULL(mdns_browse_new_with_subtype(SERVICE, PROTO, SUBTYPE, subtype_callback));
    cache_service();
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(1, s_notify_calls);
    TEST_ASSERT_EQUAL(MDNS_CACHE_UPDATED, mdns_priv_cache_update_ptr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                     INSTANCE, SERVICE, PROTO, SUBTYPE, TTL));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(1, s_subtype_calls);

    // Changes to shared record (SRV/TXT/ADDR) TTLs reach both browsers.
    TEST_ASSERT_EQUAL(MDNS_CACHE_UPDATED, mdns_priv_cache_update_srv(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                     HOSTNAME, INSTANCE, SERVICE, PROTO,
                                                                     0, 0, PORT, TTL + 1));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(2, s_notify_calls);
    TEST_ASSERT_EQUAL_size_t(2, s_subtype_calls);

    TEST_ASSERT_EQUAL(MDNS_CACHE_UPDATED, mdns_priv_cache_update_txt(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                     INSTANCE, SERVICE, PROTO, clone_txt(&s_txt), TTL + 1));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(3, s_notify_calls);
    TEST_ASSERT_EQUAL_size_t(3, s_subtype_calls);

    TEST_ASSERT_EQUAL(MDNS_CACHE_UPDATED, mdns_priv_cache_update_addr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                      HOSTNAME, &s_addr, TTL + 1));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(4, s_notify_calls);
    TEST_ASSERT_EQUAL_size_t(4, s_subtype_calls);

    // Base and subtype PTR updates notify only their matching browser.
    TEST_ASSERT_EQUAL(MDNS_CACHE_UPDATED, mdns_priv_cache_update_ptr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                     INSTANCE, SERVICE, PROTO, NULL, TTL + 1));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(5, s_notify_calls);
    TEST_ASSERT_EQUAL_size_t(4, s_subtype_calls);
    TEST_ASSERT_EQUAL_UINT32(TTL + 1, s_last_ttl);
    TEST_ASSERT_EQUAL_UINT32(TTL, s_subtype_ttl);

    TEST_ASSERT_EQUAL(MDNS_CACHE_UPDATED, mdns_priv_cache_update_ptr(test_netif(), MDNS_IP_PROTOCOL_V4,
                                                                     INSTANCE, SERVICE, PROTO, SUBTYPE, TTL + 2));
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(5, s_notify_calls);
    TEST_ASSERT_EQUAL_size_t(5, s_subtype_calls);
    TEST_ASSERT_EQUAL_UINT32(TTL + 1, s_last_ttl);
    TEST_ASSERT_EQUAL_UINT32(TTL + 2, s_subtype_ttl);
}

/*
 * The answers in a query are the querier's known answers. They must not update the browse cache,
 * even for a service type that the device advertises itself.
 */
static void test_browse_ignores_known_answers_in_queries(void)
{
    TEST_ASSERT_NOT_NULL(mdns_browse_new(ADVERTISED_SERVICE, PROTO, ptr_callback));

    uint8_t own_ptr_data[MDNS_NAME_BUF_LEN];
    size_t own_ptr_data_len = encode_dns_name(own_ptr_data, OWN_INSTANCE "." ADVERTISED_SERVICE "." PROTO ".local");
    uint8_t peer_ptr_data[MDNS_NAME_BUF_LEN];
    size_t peer_ptr_data_len = encode_dns_name(peer_ptr_data, PEER_INSTANCE "." ADVERTISED_SERVICE "." PROTO ".local");

    mdns_test_query_t queries[] = {
        { ADVERTISED_SERVICE "." PROTO ".local", MDNS_TYPE_PTR, 1 },
    };
    mdns_test_answer_t known_answers[] = {
        { ADVERTISED_SERVICE "." PROTO ".local", MDNS_TYPE_PTR, 1, TTL, own_ptr_data_len, own_ptr_data },
        { ADVERTISED_SERVICE "." PROTO ".local", MDNS_TYPE_PTR, 1, TTL, peer_ptr_data_len, peer_ptr_data },
    };

    size_t packet_len;
    uint8_t *packet = create_mdns_test_packet(queries, 1, known_answers, 2, NULL, 0, &packet_len);
    TEST_ASSERT_NOT_NULL(packet);
    // create_mdns_test_packet() sets the response flags in a packet with answers, so clear them
    packet[2] = 0;
    packet[3] = 0;
    send_packet(true, false, packet, packet_len);
    free(packet);
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(0, s_ptr_calls);

    // The same PTR record of the peer in a response is reported
    packet = create_mdns_test_packet(NULL, 0, &known_answers[1], 1, NULL, 0, &packet_len);
    TEST_ASSERT_NOT_NULL(packet);
    send_packet(true, false, packet, packet_len);
    free(packet);
    mdns_priv_cache_process_sync();
    TEST_ASSERT_EQUAL_size_t(1, s_ptr_calls);
    TEST_ASSERT_EQUAL_STRING(PEER_INSTANCE, s_ptr_instance);
}

#define LONG_TTL    4500

static void ptr_record_handler(mdns_result_t *result, void *context)
{
    (void)context;
    ptr_callback(result);
}

static bool s_resolved;

static void resolve_callback(mdns_result_t *result)
{
    s_resolved = result->hostname && result->port == PORT && result->addr;
}

esp_err_t mdns_packet_push(esp_ip_addr_t *addr, int port, mdns_if_t tcpip_if, uint8_t *data, size_t len);

// The mocked PCB layer never frees the interface slot, so register the netif only once
static void register_test_netif(void)
{
    if (mdns_priv_get_if_from_netif(test_netif()) == MDNS_MAX_INTERFACES) {
        TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif()));
    }
}

static void cache_service_ttl(uint32_t srv_ttl, uint32_t addr_ttl)
{
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_ptr(test_netif(), MDNS_IP_PROTOCOL_V4, INSTANCE, SERVICE,
                                                                       PROTO, NULL, LONG_TTL));
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_srv(test_netif(), MDNS_IP_PROTOCOL_V4, HOSTNAME, INSTANCE,
                                                                       SERVICE, PROTO, 0, 0, PORT, srv_ttl));
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_addr(test_netif(), MDNS_IP_PROTOCOL_V4, HOSTNAME, &s_addr,
                                                                        addr_ttl));
}

static void expire_for_outage(void)
{
    TEST_ASSERT_TRUE(mdns_test_clock_advance_us(191 * MDNS_US_PER_SEC));
    // The refresh queries are lost, then the short-lived records expire
    mdns_priv_cache_refresh_records(esp_timer_get_time());
    mdns_priv_cache_remove_expired_records(esp_timer_get_time());
    mdns_priv_cache_process_sync();
}

/*
 * Run the resolver once per second and check in which seconds it sends a query.
 * All queries must contain the questions of `types`, in this order.
 */
static void assert_resolve_queries(uint32_t seconds, const uint32_t *expected, size_t expected_count,
                                   const uint16_t *types, size_t types_count)
{
    size_t sent = 0;
    for (uint32_t sec = 0; sec < seconds; sec++) {
        mdns_test_tx_capture_clear();
        mdns_priv_cache_resolve_services(esp_timer_get_time());
        if (mdns_test_tx_capture_count()) {
            TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
            TEST_ASSERT_LESS_THAN_size_t(expected_count, sent);
            TEST_ASSERT_EQUAL_UINT32(expected[sent], sec);
            sent++;

            const uint8_t *packet = mdns_test_tx_capture_data();
            const size_t len = mdns_test_tx_capture_len();
            TEST_ASSERT_EQUAL_UINT8(types_count, packet[MDNS_HEAD_QUESTIONS_OFFSET + 1]);
            // The packet ends with the type and class of the last question
            const uint16_t last_type = (packet[len - 4] << 8) | packet[len - 3];
            TEST_ASSERT_EQUAL_UINT16(types[types_count - 1], last_type);
        }
        TEST_ASSERT_TRUE(mdns_test_clock_advance_us(MDNS_US_PER_SEC));
    }
    TEST_ASSERT_EQUAL_size_t(expected_count, sent);
}

static void test_browse_queries_missing_records(void)
{
    const uint16_t srv_types[] = { MDNS_TYPE_SRV, MDNS_TYPE_TXT };
    const uint16_t addr_types[] = { MDNS_TYPE_A, MDNS_TYPE_AAAA };
    const uint32_t backoff[] = { 1, 2, 4, 8, 16 };

    register_test_netif();
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, ptr_callback));
    mdns_priv_pcb_is_inited_IgnoreAndReturn(true);

    // Nothing is missing
    cache_service_ttl(TTL, TTL);
    assert_resolve_queries(10, NULL, 0, NULL, 0);

    // SRV and address expired, the PTR is still cached
    expire_for_outage();
    assert_resolve_queries(20, backoff, 5, srv_types, 2);

    // The SRV record is back without an address: the backoff restarts for the address
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_srv(test_netif(), MDNS_IP_PROTOCOL_V4, HOSTNAME, INSTANCE,
                                                                       SERVICE, PROTO, 0, 0, PORT, TTL));
    assert_resolve_queries(10, backoff, 4, addr_types, 2);

    // The interface is down: no queries, and the backoff restarts when it is up again
    mdns_priv_pcb_is_inited_IgnoreAndReturn(false);
    assert_resolve_queries(10, NULL, 0, NULL, 0);
    mdns_priv_pcb_is_inited_IgnoreAndReturn(true);
    assert_resolve_queries(3, (const uint32_t[]) {
        0, 1
    }, 2, addr_types, 2);

    // Resolved
    TEST_ASSERT_NOT_EQUAL(MDNS_CACHE_ERROR, mdns_priv_cache_update_addr(test_netif(), MDNS_IP_PROTOCOL_V4, HOSTNAME, &s_addr, TTL));
    assert_resolve_queries(20, NULL, 0, NULL, 0);
}

static void test_browse_stops_resolving_without_consumer(void)
{
    const uint16_t srv_types[] = { MDNS_TYPE_SRV, MDNS_TYPE_TXT };
    const uint32_t backoff[] = { 1, 2 };

    register_test_netif();
    mdns_priv_pcb_is_inited_IgnoreAndReturn(true);

    // A PTR-only browse doesn't need SRV and addresses
    TEST_ASSERT_NOT_NULL(mdns_browse_record_ptr_new(SERVICE, PROTO, NULL, ptr_record_handler, NULL));
    cache_service_ttl(TTL, TTL);
    expire_for_outage();
    assert_resolve_queries(10, NULL, 0, NULL, 0);

    // A service browse does, until it is deleted
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, ptr_callback));
    assert_resolve_queries(3, backoff, 2, srv_types, 2);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_browse_delete(SERVICE, PROTO));
    assert_resolve_queries(10, NULL, 0, NULL, 0);
}

/*
 * The records expire while the interface is down. After the reconnect, the responder doesn't answer PTR queries,
 * since they list the cached PTR as a known answer. The SRV query must resolve the service again.
 */
static void test_browse_resolves_again_after_outage(void)
{
    const uint16_t srv_types[] = { MDNS_TYPE_SRV, MDNS_TYPE_TXT };
    const uint32_t first_query[] = { 1 };

    register_test_netif();
    TEST_ASSERT_NOT_NULL(mdns_browse_new(SERVICE, PROTO, resolve_callback));
    mdns_priv_pcb_is_inited_IgnoreAndReturn(true);
    cache_service_ttl(TTL, TTL);
    mdns_priv_cache_process_sync();
    TEST_ASSERT_TRUE(s_resolved);

    mdns_priv_pcb_is_inited_IgnoreAndReturn(false);
    expire_for_outage();
    TEST_ASSERT_FALSE(s_resolved);

    mdns_priv_pcb_is_inited_IgnoreAndReturn(true);
    assert_resolve_queries(2, first_query, 1, srv_types, 2);

    // The responder answers with the SRV record, and the address as an additional record. No PTR.
    uint8_t srv_data[MDNS_NAME_BUF_LEN] = { 0, 0, 0, 0, PORT >> 8, PORT & 0xff };
    const size_t srv_len = 6 + encode_dns_name(srv_data + 6, HOSTNAME ".local");
    uint8_t a_data[] = { 192, 168, 1, 100 };
    mdns_test_answer_t answers[] = {
        { INSTANCE "." SERVICE "." PROTO ".local", MDNS_TYPE_SRV, 1, TTL, srv_len, srv_data },
    };
    mdns_test_answer_t additional[] = {
        { HOSTNAME ".local", MDNS_TYPE_A, 1, TTL, sizeof(a_data), a_data },
    };
    size_t len;
    uint8_t *packet = create_mdns_test_packet(NULL, 0, answers, 1, additional, 1, &len);
    TEST_ASSERT_NOT_NULL(packet);
    esp_ip_addr_t source = ESP_IP4ADDR_INIT(192, 168, 1, 100);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_packet_push(&source, MDNS_SERVICE_PORT, mdns_priv_get_if_from_netif(test_netif()), packet, len));
    free(packet);
    mdns_priv_cache_process_sync();
    TEST_ASSERT_TRUE(s_resolved);
    assert_resolve_queries(10, NULL, 0, NULL, 0);
}

void run_unity_tests(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_browse_add_delete_sequence);
    RUN_TEST(test_browse_cached_result_and_delete);
    RUN_TEST(test_browse_matches_service_and_requires_ptr);
    RUN_TEST(test_browse_goodbye_and_rediscovery);
    RUN_TEST(test_browse_subtype_update_filtering);
    RUN_TEST(test_browse_ignores_known_answers_in_queries);
    RUN_TEST(test_browse_resolves_again_after_outage);
    RUN_TEST(test_browse_queries_missing_records);
    RUN_TEST(test_browse_stops_resolving_without_consumer);
    UNITY_END();
}
