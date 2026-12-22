/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <string.h>

#include "unity.h"
#include "unity_main.h"
#include "create_test_packet.h"
#include "mock_mdns_pcb.h"
#include "mdns.h"
#include "mdns_private.h"
#include "mdns_send.h"
#include "mdns_mem_caps_test.h"
#include "mdns_networking_test.h"
#include "mdns_test_clock.h"

static mdns_tx_packet_t *s_sent_packet;
static esp_ip_addr_t s_response_dst;

// Keeps the packet instead of freeing it: the engine stub runs a queued action at once, so
// mdns_priv_send_packets() still uses the packet after this call.
static void mdns_priv_pcb_schedule_tx_packet_Callback(mdns_tx_packet_t *packet, int cmock_num_calls)
{
    TEST_ASSERT_NULL(s_sent_packet);
    s_sent_packet = packet;
    s_response_dst = packet->dst;
}

void setup_cmock(void)
{
    mdns_priv_probe_all_pcbs_CMockIgnore();
    mdns_priv_pcb_announce_CMockIgnore();
    mdns_priv_pcb_send_bye_service_CMockIgnore();
    mdns_priv_pcb_check_probing_services_CMockIgnore();
    mdns_priv_pcb_is_after_probing_IgnoreAndReturn(true);
    mdns_priv_pcb_is_off_IgnoreAndReturn(false);
    mdns_priv_pcb_check_for_duplicates_IgnoreAndReturn(false);
    mdns_priv_pcb_schedule_tx_packet_Stub(mdns_priv_pcb_schedule_tx_packet_Callback);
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

// Known answers of a query for the services of type _known._tcp
typedef struct {
    const char *owner;
    const char *name;
    uint32_t ttl;
} known_answer_t;

/*
 * Sends questions with known answers, and captures the response. The device has two services of the type
 * _known._tcp: one without an instance name, which uses the default instance "test2", and "named". The
 * first one has the subtype "special".
 */
static void send_questions(mdns_test_query_t *questions, size_t question_count, const known_answer_t *known,
                           size_t known_count)
{
    mdns_test_answer_t answers[2];
    uint8_t ptr_data[2][MDNS_NAME_BUF_LEN];
    TEST_ASSERT_LESS_OR_EQUAL_size_t(2, known_count);
    for (size_t i = 0; i < known_count; i++) {
        size_t len = encode_dns_name(ptr_data[i], known[i].name);
        answers[i] = (mdns_test_answer_t) {
            known[i].owner, MDNS_TYPE_PTR, 1, known[i].ttl, len, ptr_data[i]
        };
    }

    mdns_service_remove_all();
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(NULL, "_known", "_tcp", 80, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add("named", "_known", "_tcp", 81, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_subtype_add_for_host("test2", "_known", "_tcp", NULL, "special"));
    mdns_priv_clear_tx_queue();
    mdns_test_tx_capture_clear();

    size_t packet_len;
    uint8_t *packet = create_mdns_test_packet(questions, question_count, answers, known_count, NULL, 0, &packet_len);
    TEST_ASSERT_NOT_NULL(packet);
    // create_mdns_test_packet() marks a packet with answers as a response, but this is a query
    memset(&packet[MDNS_HEAD_FLAGS_OFFSET], 0, sizeof(uint16_t));
    send_packet(true, false, packet, packet_len);
    free(packet);

    // Responses to shared questions are sent after up to 100 ms
    mdns_test_clock_advance_us(200 * 1000);
    mdns_priv_send_packets();
    if (s_sent_packet) {
        mdns_priv_free_tx_packet(s_sent_packet);
        s_sent_packet = NULL;
    }
    mdns_service_remove_all();
}

static void query_with_known_answers(const char *question, uint16_t type, const known_answer_t *known,
                                     size_t known_count)
{
    mdns_test_query_t questions[] = {{ question, type, 1 }};
    send_questions(questions, 1, known, known_count);
}

static bool response_contains(const char *label)
{
    return packet_contains_dns_label(mdns_test_tx_capture_data(), mdns_test_tx_capture_len(), label);
}

static void test_known_answer_of_default_instance(void)
{
    known_answer_t known[] = {{ "_known._tcp.local", "test2._known._tcp.local", MDNS_ANSWER_PTR_TTL }};
    query_with_known_answers("_known._tcp.local", MDNS_TYPE_PTR, known, 1);

    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_TRUE(response_contains("named"));
    TEST_ASSERT_FALSE(response_contains("test2"));
}

static void test_known_answer_of_named_instance(void)
{
    known_answer_t known[] = {{ "_known._tcp.local", "named._known._tcp.local", MDNS_ANSWER_PTR_TTL }};
    query_with_known_answers("_known._tcp.local", MDNS_TYPE_PTR, known, 1);

    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_TRUE(response_contains("test2"));
    TEST_ASSERT_FALSE(response_contains("named"));
}

static void test_known_answers_of_all_instances(void)
{
    known_answer_t known[] = {
        { "_known._tcp.local", "test2._known._tcp.local", MDNS_ANSWER_PTR_TTL },
        { "_known._tcp.local", "named._known._tcp.local", MDNS_ANSWER_PTR_TTL },
    };
    query_with_known_answers("_known._tcp.local", MDNS_TYPE_PTR, known, 2);

    TEST_ASSERT_EQUAL_size_t(0, mdns_test_tx_capture_count());
}

// RFC 6762 section 7.1: a known answer counts if its TTL is at least half of the correct value
static void test_known_answer_about_to_expire(void)
{
    known_answer_t known[] = {{ "_known._tcp.local", "test2._known._tcp.local", MDNS_ANSWER_PTR_TTL / 2 - 1 }};
    query_with_known_answers("_known._tcp.local", MDNS_TYPE_PTR, known, 1);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_TRUE(response_contains("test2"));
    TEST_ASSERT_TRUE(response_contains("named"));

    known[0].ttl = MDNS_ANSWER_PTR_TTL / 2;
    query_with_known_answers("_known._tcp.local", MDNS_TYPE_PTR, known, 1);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_FALSE(response_contains("test2"));
    TEST_ASSERT_TRUE(response_contains("named"));
}

// An ANY question for a service type is answered with PTR records, like a PTR question
static void test_known_answers_of_any_question_for_type(void)
{
    known_answer_t known[] = {{ "_known._tcp.local", "test2._known._tcp.local", MDNS_ANSWER_PTR_TTL }};
    query_with_known_answers("_known._tcp.local", MDNS_TYPE_ANY, known, 1);

    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_TRUE(response_contains("named"));
    TEST_ASSERT_FALSE(response_contains("test2"));
}

// An ANY question for an instance asks for its SRV and TXT records, which a known PTR record does not answer
static void test_known_answer_does_not_answer_any_question_for_instance(void)
{
    known_answer_t known[] = {{ "_known._tcp.local", "test2._known._tcp.local", MDNS_ANSWER_PTR_TTL }};
    query_with_known_answers("test2._known._tcp.local", MDNS_TYPE_ANY, known, 1);

    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_TRUE(response_contains("test2"));
}

static void test_known_answer_does_not_answer_subtype_question(void)
{
    known_answer_t known[] = {{ "_known._tcp.local", "test2._known._tcp.local", MDNS_ANSWER_PTR_TTL }};
    query_with_known_answers("special._sub._known._tcp.local", MDNS_TYPE_PTR, known, 1);

    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_TRUE(response_contains("special"));
    TEST_ASSERT_TRUE(response_contains("test2"));
}

// A question that asks for a unicast response has no effect on the destination if all its answers are known
static void test_known_answers_of_unicast_question_keep_response_multicast(void)
{
    const uint16_t unicast_class = 0x8001;
    mdns_test_query_t questions[] = {
        { "_known._tcp.local", MDNS_TYPE_PTR, unicast_class },
        { "named._known._tcp.local", MDNS_TYPE_SRV, 1 },
    };
    known_answer_t known[] = {
        { "_known._tcp.local", "test2._known._tcp.local", MDNS_ANSWER_PTR_TTL },
        { "_known._tcp.local", "named._known._tcp.local", MDNS_ANSWER_PTR_TTL },
    };
    const esp_ip_addr_t multicast = ESP_IP4ADDR_INIT(224, 0, 0, 251);

    send_questions(questions, 2, known, 2);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_EQUAL_HEX32(multicast.u_addr.ip4.addr, s_response_dst.u_addr.ip4.addr);

    // Without the known answers, the first question has answers, so the response is unicast
    send_questions(questions, 2, NULL, 0);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_NOT_EQUAL(multicast.u_addr.ip4.addr, s_response_dst.u_addr.ip4.addr);
}

static void test_known_answer_of_service_type(void)
{
    query_with_known_answers("_services._dns-sd._udp.local", MDNS_TYPE_PTR, NULL, 0);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    TEST_ASSERT_TRUE(response_contains("_known"));

    known_answer_t known[] = {{ "_services._dns-sd._udp.local", "_known._tcp.local", MDNS_ANSWER_PTR_TTL }};
    query_with_known_answers("_services._dns-sd._udp.local", MDNS_TYPE_PTR, known, 1);
    TEST_ASSERT_EQUAL_size_t(0, mdns_test_tx_capture_count());
}

void run_unity_tests(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_dispatch_tx_packet);
    RUN_TEST(test_cleanup_tx_action_of_scheduled_packet);
    RUN_TEST(test_subtype_bye_resolves_null_instance);
    RUN_TEST(test_known_answer_of_default_instance);
    RUN_TEST(test_known_answer_of_named_instance);
    RUN_TEST(test_known_answers_of_all_instances);
    RUN_TEST(test_known_answer_about_to_expire);
    RUN_TEST(test_known_answers_of_unicast_question_keep_response_multicast);
    RUN_TEST(test_known_answer_of_service_type);
    RUN_TEST(test_known_answers_of_any_question_for_type);
    RUN_TEST(test_known_answer_does_not_answer_any_question_for_instance);
    RUN_TEST(test_known_answer_does_not_answer_subtype_question);

    UNITY_END();
}
