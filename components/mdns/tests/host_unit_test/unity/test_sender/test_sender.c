/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <string.h>

#include "unity.h"
#include "unity_main.h"
#include "mock_mdns_pcb.h"
#include "mdns.h"
#include "mdns_private.h"
#include "mdns_send.h"
#include "mdns_responder.h"
#include "mdns_mem_caps_test.h"
#include "mdns_networking_test.h"

static bool s_has_duplicate_if; // mdns_priv_pcb_check_for_duplicates() returns this

static bool check_for_duplicates_stub(mdns_if_t tcpip_if, int cmock_num_calls)
{
    return s_has_duplicate_if;
}

void setup_cmock(void)
{
    mdns_priv_probe_all_pcbs_CMockIgnore();
    mdns_priv_pcb_announce_CMockIgnore();
    mdns_priv_pcb_send_bye_service_CMockIgnore();
    mdns_priv_pcb_check_probing_services_CMockIgnore();
    mdns_priv_pcb_is_after_probing_IgnoreAndReturn(true);
    mdns_priv_pcb_is_duplicate_IgnoreAndReturn(false);
    mdns_priv_pcb_check_for_duplicates_Stub(check_for_duplicates_stub);
}

void mdns_test_set_up(void)
{
    mdns_test_set_if_ready(MDNS_IP_PROTOCOL_V4, true);
    mdns_test_set_if_ready(MDNS_IP_PROTOCOL_V6, true);
    mdns_test_set_ip4_addr(0xC0A80164); // 192.168.1.100
    mdns_test_set_ip6_count(1);
    mdns_test_set_ip6_linklocal(true);
    s_has_duplicate_if = false;
}

static bool packet_contains_dns_label(const uint8_t *packet, size_t len, const char *label)
{
    const size_t label_len = strlen(label);
    if (label_len == 0 || label_len > 63 || len < (label_len + 1)) {
        return false;
    }

    for (size_t i = 0; i + label_len < len; i++) {
        if (packet[i] == (uint8_t)label_len && memcmp(&packet[i + 1], label, label_len) == 0) {
            return true;
        }
    }
    return false;
}

static void test_dispatch_tx_packet(void)
{
    mdns_tx_packet_t p = {};
    mdns_priv_dispatch_tx_packet(&p);
}

static void test_cleanup_tx_action_of_scheduled_packet(void)
{
    size_t baseline = mdns_mem_get_allocation_counts();
    mdns_tx_packet_t *packet = mdns_priv_alloc_packet(0, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_NOT_NULL(packet);
    mdns_priv_send_after(packet, 0);

    // State left by mdns_priv_send_packets() for a due packet whose action has not run yet:
    // the packet is marked as queued and stays linked in the TX queue
    packet->queued = true;
    mdns_action_t action = { .type = ACTION_TX_HANDLE };
    action.data.tx_handle.packet = packet;

    // mdns_free() cleans up the pending actions first, then clears the TX queue
    mdns_priv_send_action(&action, ACTION_CLEANUP);
    mdns_priv_clear_tx_queue();

    TEST_ASSERT_EQUAL_size_t(baseline, mdns_mem_get_allocation_counts());
}

/*
 * Subtype goodbye with instance_name == NULL (find-first-service) must use the
 * resolved default instance in the PTR FQDN, same as other send paths.
 */
static void test_subtype_bye_resolves_null_instance(void)
{
    const char *service = "_byetest";
    const char *proto = "_tcp";
    const char *subtype = "gone";
    const char *default_instance = "test2";

    mdns_service_remove_all();
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(NULL, service, proto, 80, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_subtype_add_for_host(NULL, service, proto, NULL, subtype));

    mdns_test_tx_capture_clear();
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_subtype_remove_for_host(NULL, service, proto, NULL, subtype));

    TEST_ASSERT_GREATER_THAN_size_t(0, mdns_test_tx_capture_count());
    TEST_ASSERT_GREATER_THAN_size_t(MDNS_HEAD_LEN, mdns_test_tx_capture_len());

    const uint8_t *pkt = mdns_test_tx_capture_data();
    const size_t pkt_len = mdns_test_tx_capture_len();
    const uint16_t answers = ((uint16_t)pkt[MDNS_HEAD_ANSWERS_OFFSET] << 8) | pkt[MDNS_HEAD_ANSWERS_OFFSET + 1];

    TEST_ASSERT_EQUAL_UINT16(1, answers);
    TEST_ASSERT_TRUE(packet_contains_dns_label(pkt, pkt_len, subtype));
    TEST_ASSERT_TRUE(packet_contains_dns_label(pkt, pkt_len, "_sub"));
    TEST_ASSERT_TRUE(packet_contains_dns_label(pkt, pkt_len, default_instance));
    TEST_ASSERT_TRUE(packet_contains_dns_label(pkt, pkt_len, service));
    TEST_ASSERT_TRUE(packet_contains_dns_label(pkt, pkt_len, proto));

    mdns_service_remove_all();
}

static uint16_t read_u16(const uint8_t *data)
{
    return ((uint16_t)data[0] << 8) | data[1];
}

/*
 * Sends the AAAA record of our own host ("test.local") in the given section of a packet.
 * Returns the number of records in that section of the sent packet.
 */
static uint16_t send_self_record(uint16_t type, bool in_probe_records, bool bye)
{
    mdns_tx_packet_t *packet = mdns_priv_alloc_packet(0, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_NOT_NULL(packet);
    TEST_ASSERT_TRUE(mdns_priv_create_answer(in_probe_records ? &packet->servers : &packet->answers, type,
                                             NULL, mdns_priv_get_self_host(), true, bye));
    mdns_test_tx_capture_clear();
    mdns_priv_dispatch_tx_packet(packet);
    mdns_priv_free_tx_packet(packet);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    const uint8_t *pkt = mdns_test_tx_capture_data();
    return read_u16(pkt + (in_probe_records ? MDNS_HEAD_SERVERS_OFFSET : MDNS_HEAD_ANSWERS_OFFSET));
}

static uint16_t send_self_aaaa(bool in_probe_records, bool bye)
{
    return send_self_record(MDNS_TYPE_AAAA, in_probe_records, bye);
}

static uint16_t send_self_a(bool in_probe_records, bool bye)
{
    return send_self_record(MDNS_TYPE_A, in_probe_records, bye);
}

/*
 * Without an IPv6 address, the AAAA record of our own host becomes an NSEC record that lists only A
 * (RFC 6762, section 6.1), so that a resolver does not wait for a AAAA record.
 */
static void test_aaaa_without_ipv6_sends_nsec(void)
{
    static const uint8_t expected[] = {
        4, 't', 'e', 's', 't', 5, 'l', 'o', 'c', 'a', 'l', 0,   // owner: test.local
        0x00, 0x2F,                                             // type NSEC
        0x80, 0x01,                                             // class IN, cache flush
        0x00, 0x00, 0x00, MDNS_ANSWER_AAAA_TTL,                 // TTL
        0x00, 15,                                               // data length
        4, 't', 'e', 's', 't', 5, 'l', 'o', 'c', 'a', 'l', 0,   // next domain name: test.local
        0x00, 0x01, 0x40,                                       // type bitmap: A
    };
    mdns_test_set_ip6_count(0);

    TEST_ASSERT_EQUAL_UINT16(1, send_self_aaaa(false, false));
    TEST_ASSERT_EQUAL_size_t(MDNS_HEAD_LEN + sizeof(expected), mdns_test_tx_capture_len());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, mdns_test_tx_capture_data() + MDNS_HEAD_LEN, sizeof(expected));

    // Not in the records of a probe, and not in a goodbye
    TEST_ASSERT_EQUAL_UINT16(0, send_self_aaaa(true, false));
    TEST_ASSERT_EQUAL_UINT16(0, send_self_aaaa(false, true));

    // Without an IPv4 address either: nothing, because the NSEC record would list A
    mdns_test_set_ip4_addr(0);
    TEST_ASSERT_EQUAL_UINT16(0, send_self_aaaa(false, false));
    mdns_test_set_ip4_addr(0xC0A80164);
    mdns_test_set_if_ready(MDNS_IP_PROTOCOL_V4, false);
    TEST_ASSERT_EQUAL_UINT16(0, send_self_aaaa(false, false));
}

/*
 * An IPv6 address can exist before the IPv6 PCB is ready: no NSEC record then, which would deny it.
 */
static void test_aaaa_with_ipv6_not_ready_sends_nothing(void)
{
    mdns_test_set_if_ready(MDNS_IP_PROTOCOL_V6, false);
    TEST_ASSERT_EQUAL_UINT16(0, send_self_aaaa(false, false));
}

/*
 * Without an IPv6 address on this interface, but with a duplicate interface on the same network:
 * the AAAA record of the other interface, no NSEC record.
 */
static void test_aaaa_without_ipv6_on_duplicate_interface_sends_other_aaaa(void)
{
    mdns_test_set_ip6_count(0);
    s_has_duplicate_if = true;
    TEST_ASSERT_EQUAL_UINT16(1, send_self_aaaa(false, false));
    const uint8_t *record = mdns_test_tx_capture_data() + MDNS_HEAD_LEN;
    TEST_ASSERT_EQUAL_UINT16(MDNS_TYPE_AAAA, read_u16(record + 12)); // after the owner name "test.local"
}

static void test_aaaa_with_ipv6_sends_aaaa(void)
{
    TEST_ASSERT_EQUAL_UINT16(1, send_self_aaaa(false, false));
    const uint8_t *record = mdns_test_tx_capture_data() + MDNS_HEAD_LEN;
    TEST_ASSERT_EQUAL_UINT16(MDNS_TYPE_AAAA, read_u16(record + 12)); // after the owner name "test.local"
}

/*
 * Without an IPv6 address on this interface, and a duplicate interface without one either: NSEC record.
 */
static void test_aaaa_without_ipv6_on_both_duplicate_interfaces_sends_nsec(void)
{
    mdns_test_set_ip6_count(0);
    mdns_test_set_ip6_linklocal(false);
    s_has_duplicate_if = true;
    TEST_ASSERT_EQUAL_UINT16(1, send_self_aaaa(false, false));
    const uint8_t *record = mdns_test_tx_capture_data() + MDNS_HEAD_LEN;
    TEST_ASSERT_EQUAL_UINT16(MDNS_TYPE_NSEC, read_u16(record + 12)); // after the owner name "test.local"
}

/*
 * Without an IPv4 address (IPv6-only host), the A record of our own host becomes an NSEC record that lists only AAAA.
 */
static void test_a_without_ipv4_sends_nsec(void)
{
    static const uint8_t expected[] = {
        4, 't', 'e', 's', 't', 5, 'l', 'o', 'c', 'a', 'l', 0,   // owner: test.local
        0x00, 0x2F,                                             // type NSEC
        0x80, 0x01,                                             // class IN, cache flush
        0x00, 0x00, 0x00, MDNS_ANSWER_AAAA_TTL,                 // TTL
        0x00, 18,                                               // data length
        4, 't', 'e', 's', 't', 5, 'l', 'o', 'c', 'a', 'l', 0,   // next domain name: test.local
        0x00, 0x04, 0x00, 0x00, 0x00, 0x08,                     // type bitmap: AAAA (type 28)
    };
    mdns_test_set_ip4_addr(0);

    TEST_ASSERT_EQUAL_UINT16(1, send_self_a(false, false));
    TEST_ASSERT_EQUAL_size_t(MDNS_HEAD_LEN + sizeof(expected), mdns_test_tx_capture_len());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, mdns_test_tx_capture_data() + MDNS_HEAD_LEN, sizeof(expected));

    // Not in the records of a probe, and not in a goodbye
    TEST_ASSERT_EQUAL_UINT16(0, send_self_a(true, false));
    TEST_ASSERT_EQUAL_UINT16(0, send_self_a(false, true));

    // IPv6 not ready yet: nothing, the NSEC record would list a AAAA record that is not sent
    mdns_test_set_if_ready(MDNS_IP_PROTOCOL_V6, false);
    TEST_ASSERT_EQUAL_UINT16(0, send_self_a(false, false));
}

/*
 * A host with both address types sends both records and no NSEC record
 */
static void test_a_with_ipv4_sends_a(void)
{
    TEST_ASSERT_EQUAL_UINT16(1, send_self_a(false, false));
    const uint8_t *record = mdns_test_tx_capture_data() + MDNS_HEAD_LEN;
    TEST_ASSERT_EQUAL_UINT16(MDNS_TYPE_A, read_u16(record + 12)); // after the owner name "test.local"
}

/*
 * A packet that asks for both address types of an IPv4-only host (and of an IPv6-only host) has exactly one NSEC record
 */
static void test_both_address_types_send_one_nsec(void)
{
    for (int ipv6_only = 0; ipv6_only < 2; ipv6_only++) {
        mdns_test_set_ip4_addr(ipv6_only ? 0 : 0xC0A80164);
        mdns_test_set_ip6_count(ipv6_only ? 1 : 0);

        mdns_tx_packet_t *packet = mdns_priv_alloc_packet(0, MDNS_IP_PROTOCOL_V4);
        TEST_ASSERT_NOT_NULL(packet);
        TEST_ASSERT_TRUE(mdns_priv_create_answer(&packet->answers, MDNS_TYPE_A, NULL, mdns_priv_get_self_host(), true, false));
        TEST_ASSERT_TRUE(mdns_priv_create_answer(&packet->answers, MDNS_TYPE_AAAA, NULL, mdns_priv_get_self_host(), true, false));
        mdns_test_tx_capture_clear();
        mdns_priv_dispatch_tx_packet(packet);
        mdns_priv_free_tx_packet(packet);
        TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());

        const uint8_t *pkt = mdns_test_tx_capture_data();
        const size_t len = mdns_test_tx_capture_len();
        TEST_ASSERT_EQUAL_UINT16(2, read_u16(pkt + MDNS_HEAD_ANSWERS_OFFSET)); // the address record and the NSEC record
        int nsec_count = 0;
        for (size_t i = MDNS_HEAD_LEN; i + 12 + 2 <= len; i++) {
            // owner "test.local", in full or as a pointer to it, followed by the type
            if (memcmp(pkt + i, "\x04test\x05local\x00", 12) == 0 && read_u16(pkt + i + 12) == MDNS_TYPE_NSEC) {
                nsec_count++;
            } else if (pkt[i] == 0xC0 && pkt[i + 1] == MDNS_HEAD_LEN && read_u16(pkt + i + 2) == MDNS_TYPE_NSEC) {
                nsec_count++;
            }
        }
        TEST_ASSERT_EQUAL_INT(1, nsec_count);
    }
}

/*
 * Without any address, there is nothing to say: no NSEC record
 */
static void test_no_address_sends_no_nsec(void)
{
    mdns_test_set_ip4_addr(0);
    mdns_test_set_ip6_count(0);
    TEST_ASSERT_EQUAL_UINT16(0, send_self_a(false, false));
    TEST_ASSERT_EQUAL_UINT16(0, send_self_aaaa(false, false));
}

void run_unity_tests(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_dispatch_tx_packet);
    RUN_TEST(test_cleanup_tx_action_of_scheduled_packet);
    RUN_TEST(test_subtype_bye_resolves_null_instance);
    RUN_TEST(test_aaaa_without_ipv6_sends_nsec);
    RUN_TEST(test_aaaa_with_ipv6_sends_aaaa);
    RUN_TEST(test_aaaa_with_ipv6_not_ready_sends_nothing);
    RUN_TEST(test_aaaa_without_ipv6_on_duplicate_interface_sends_other_aaaa);
    RUN_TEST(test_aaaa_without_ipv6_on_both_duplicate_interfaces_sends_nsec);
    RUN_TEST(test_a_without_ipv4_sends_nsec);
    RUN_TEST(test_a_with_ipv4_sends_a);
    RUN_TEST(test_both_address_types_send_one_nsec);
    RUN_TEST(test_no_address_sends_no_nsec);

    UNITY_END();
}
