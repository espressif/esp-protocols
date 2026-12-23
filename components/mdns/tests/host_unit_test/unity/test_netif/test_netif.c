/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "esp_netif_types.h"
#include "mdns.h"
#include "mdns_mem_caps.h"
#include "mdns_mem_caps_test.h"
#include "mdns_netif.h"
#include "mdns_netif_access.h"
#include "mdns_netif_test.h"
#include "mdns_networking.h"
#include "mdns_networking_test.h"
#include "mdns_pcb.h"
#include "mdns_private.h"
#include "mdns_responder.h"
#include "mdns_send.h"
#include "unity.h"
#include "unity_internals.h"

// Delegated hostname of the send path tests
#define ALIAS_HOSTNAME "alias"

// Provide mock `esp_netif_t` pointers
static uint8_t s_netif_storage_a;
static uint8_t s_netif_storage_b;

// ----------------- Helper functions -----------------

static esp_netif_t *test_netif_a(void)
{
    return (esp_netif_t *)&s_netif_storage_a;
}

static esp_netif_t *test_netif_b(void)
{
    return (esp_netif_t *)&s_netif_storage_b;
}

static mdns_if_t find_netif_slot(esp_netif_t *esp_netif)
{
    for (mdns_if_t i = 0; i < MDNS_MAX_INTERFACES; ++i) {
        if (mdns_priv_get_esp_netif(i) == esp_netif) {
            return i;
        }
    }
    return MDNS_MAX_INTERFACES;
}

static void assert_memory(size_t baseline)
{
    TEST_ASSERT_EQUAL_size_t(baseline, mdns_mem_get_allocation_counts());
}

// ----------------- Test functions -----------------

void mdns_test_tear_down(void)
{
    // Reset the PCBs and free the slots, also after a failed assertion. The PCB module keeps its
    // state between the tests, and resetting the stub does not reset it. The PCB deinit comes
    // first, because disabling a PCB can drop the netif of its slot.
    mdns_delegate_hostname_remove(ALIAS_HOSTNAME);
    mdns_priv_pcb_deinit();
    mdns_unregister_netif(test_netif_a());
    mdns_unregister_netif(test_netif_b());
    mdns_test_networking_track_ready(false);
    mdns_test_netif_clear_ip4();
    mdns_test_netif_clear_ip6();
    mdns_test_netif_unpair_all();
}

void setup_cmock(void)
{
}

static void test_netif_init_clears_duplicate_interfaces(void)
{
    mdns_test_networking_track_ready(true);

    // mdns_priv_netif_deinit() clears the duplicate interfaces, so this test checks the state from
    // before the first deinit in the process. It must run before any other test that deinitializes
    // the netifs.
    TEST_ASSERT_EQUAL(ESP_OK, mdns_priv_netif_init());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_a()));
    mdns_if_t slot = find_netif_slot(test_netif_a());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, slot);

    mdns_if_t other_if = mdns_priv_netif_get_other_interface(slot);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_unregister_netif(test_netif_a()));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_priv_netif_deinit());
    // A registered netif has no duplicate interface.
    TEST_ASSERT_EQUAL(MDNS_MAX_INTERFACES, other_if);
}

static void test_unregister_netif_resets_interface(void)
{
    mdns_test_networking_track_ready(true);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_a()));
    mdns_if_t slot = find_netif_slot(test_netif_a());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, slot);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
    TEST_ASSERT_TRUE(mdns_priv_if_ready(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_TRUE(mdns_priv_if_ready(slot, MDNS_IP_PROTOCOL_V6));

    // Unregistering the netif disables the interface of its slot.
    TEST_ASSERT_EQUAL(ESP_OK, mdns_unregister_netif(test_netif_a()));
    TEST_ASSERT_FALSE(mdns_priv_if_ready(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_FALSE(mdns_priv_if_ready(slot, MDNS_IP_PROTOCOL_V6));
    // The interface leaves the multicast groups through the netif before the slot is cleared.
    TEST_ASSERT_EQUAL_PTR(test_netif_a(), mdns_test_networking_deinit_netif(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_PTR(test_netif_a(), mdns_test_networking_deinit_netif(slot, MDNS_IP_PROTOCOL_V6));
    TEST_ASSERT_EQUAL(MDNS_MAX_INTERFACES, find_netif_slot(test_netif_a()));
    // The slot holds no probe state now. Probes that the responder started before this test are
    // gone, so measure the allocations from here.
    size_t baseline = mdns_mem_get_allocation_counts();

    // A netif registered in the same slot initializes the interface again when it is enabled.
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_b()));
    TEST_ASSERT_EQUAL(slot, find_netif_slot(test_netif_b()));
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
    TEST_ASSERT_EQUAL_size_t(2, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_size_t(2, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V6));

    TEST_ASSERT_EQUAL(ESP_OK, mdns_unregister_netif(test_netif_b()));
    TEST_ASSERT_EQUAL(MDNS_MAX_INTERFACES, find_netif_slot(test_netif_b()));
    assert_memory(baseline);
}

// ----------------- Lifecycle tests -----------------
//
// The networking stub counts the init and deinit calls per interface and protocol. Every join
// must have a matching leave, because the networking layers count the memberships. So each test
// checks that the interface is ready exactly when the inits exceed the deinits by one.

static void assert_balanced(mdns_if_t slot, mdns_ip_protocol_t proto, bool expect_ready)
{
    size_t inits = mdns_test_networking_init_count(slot, proto);
    size_t deinits = mdns_test_networking_deinit_count(slot, proto);
    TEST_ASSERT_EQUAL(expect_ready, mdns_priv_if_ready(slot, proto));
    TEST_ASSERT_EQUAL_size_t(expect_ready ? 1 : 0, inits - deinits);
}

// Make sure that the netif is registered in the slot. Disabling a protocol can drop the netif of
// the slot, which is not what these tests check.
static void ensure_netif_a_registered(mdns_if_t slot)
{
    if (find_netif_slot(test_netif_a()) != slot) {
        TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_a()));
    }
    TEST_ASSERT_EQUAL(slot, find_netif_slot(test_netif_a()));
}

static mdns_if_t register_netif_a(void)
{
    mdns_test_networking_track_ready(true);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_a()));
    mdns_if_t slot = find_netif_slot(test_netif_a());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, slot);
    return slot;
}

static void test_pcb_enable_disable_cycles_are_balanced(void)
{
    mdns_if_t slot = register_netif_a();

    for (int i = 0; i < 5; ++i) {
        mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
        mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
        assert_balanced(slot, MDNS_IP_PROTOCOL_V4, true);
        assert_balanced(slot, MDNS_IP_PROTOCOL_V6, true);
        // Disable in the other order than the enable, the protocols do not depend on each other
        mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
        mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V6);
        assert_balanced(slot, MDNS_IP_PROTOCOL_V4, false);
        assert_balanced(slot, MDNS_IP_PROTOCOL_V6, false);
        ensure_netif_a_registered(slot);
    }
    TEST_ASSERT_EQUAL_size_t(5, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_size_t(5, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V6));
}

static void test_pcb_protocols_are_independent(void)
{
    mdns_if_t slot = register_netif_a();

    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);

    // Disabling one protocol leaves the other one running, and enabling it again works
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, false);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V6, true);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, true);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V6, true);
    TEST_ASSERT_EQUAL_size_t(2, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V6));

    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V6);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, true);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V6, false);
}

static void test_pcb_repeated_enable_and_disable_do_not_unbalance(void)
{
    mdns_if_t slot = register_netif_a();

    // Disabling an interface that was never enabled does not leave a group
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_EQUAL_size_t(0, mdns_test_networking_deinit_count(slot, MDNS_IP_PROTOCOL_V4));
    ensure_netif_a_registered(slot);

    // The second enable of a running protocol restarts it without a second join
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, true);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V4));

    // The second disable does not leave the group again
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, false);
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_networking_deinit_count(slot, MDNS_IP_PROTOCOL_V4));
}

static void test_pcb_failed_init_leaves_interface_off_and_retries(void)
{
    mdns_if_t slot = register_netif_a();

    mdns_test_networking_fail_init(true);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_FALSE(mdns_priv_if_ready(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_FALSE(mdns_priv_pcb_is_inited(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_size_t(0, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V4));
    // The networking layer released what it joined, mDNS has nothing left to leave
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_EQUAL_size_t(0, mdns_test_networking_deinit_count(slot, MDNS_IP_PROTOCOL_V4));
    ensure_netif_a_registered(slot);

    // Failing on the first try does not block the next one
    mdns_test_networking_fail_init(false);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_TRUE(mdns_priv_pcb_is_inited(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_size_t(1, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V4));
    // The failure of one protocol does not affect the other one
    mdns_test_networking_fail_init(true);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, true);
    TEST_ASSERT_FALSE(mdns_priv_if_ready(slot, MDNS_IP_PROTOCOL_V6));
}

static void test_pcb_unregister_with_one_protocol_enabled(void)
{
    mdns_if_t slot = register_netif_a();

    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_unregister_netif(test_netif_a()));
    assert_balanced(slot, MDNS_IP_PROTOCOL_V6, false);
    // The protocol that was not enabled has no group to leave
    TEST_ASSERT_EQUAL_size_t(0, mdns_test_networking_init_count(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_size_t(0, mdns_test_networking_deinit_count(slot, MDNS_IP_PROTOCOL_V4));
}

static void test_pcb_deinit_leaves_every_enabled_interface(void)
{
    mdns_if_t slot_a = register_netif_a();
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_b()));
    mdns_if_t slot_b = find_netif_slot(test_netif_b());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, slot_b);

    mdns_priv_pcb_enable(slot_a, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot_a, MDNS_IP_PROTOCOL_V6);
    mdns_priv_pcb_enable(slot_b, MDNS_IP_PROTOCOL_V4);

    // This is what mdns_free() does
    mdns_priv_pcb_deinit();
    TEST_ASSERT_FALSE(mdns_priv_if_ready(slot_a, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_FALSE(mdns_priv_if_ready(slot_a, MDNS_IP_PROTOCOL_V6));
    TEST_ASSERT_FALSE(mdns_priv_if_ready(slot_b, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_PTR(test_netif_a(), mdns_test_networking_deinit_netif(slot_a, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_PTR(test_netif_b(), mdns_test_networking_deinit_netif(slot_b, MDNS_IP_PROTOCOL_V4));
}

static void test_pcb_netif_deinit_disables_all_interfaces(void)
{
    mdns_if_t slot = register_netif_a();

    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_priv_netif_deinit());
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, false);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V6, false);
}

static void test_pcb_cycles_do_not_leak_memory(void)
{
    mdns_if_t slot = register_netif_a();

    // One round settles the lazily allocated state
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_unregister_netif(test_netif_a()));
    size_t baseline = mdns_mem_get_allocation_counts();

    for (int i = 0; i < 10; ++i) {
        TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_a()));
        mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
        mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);
        TEST_ASSERT_EQUAL(ESP_OK, mdns_unregister_netif(test_netif_a()));
    }
    assert_memory(baseline);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V4, false);
    assert_balanced(slot, MDNS_IP_PROTOCOL_V6, false);
}

// ----------------- Send path tests -----------------

#define ALIAS_IP_A ESP_IP4TOADDR(169, 254, 1, 2)
#define ALIAS_IP_B ESP_IP4TOADDR(192, 168, 4, 1)
#define ALIAS_IP_FOREIGN ESP_IP4TOADDR(10, 0, 0, 7)

// IPv6 addresses of the send path tests. The words are stored as they are, so the values only
// need to differ.
static const esp_ip6_addr_t s_ip6_a_link_local = { .addr = { 0xFE80, 0, 0, 0x0A } };
static const esp_ip6_addr_t s_ip6_a_global = { .addr = { 0x20010DB8, 0, 0, 0x0A } };
static const esp_ip6_addr_t s_ip6_b_link_local = { .addr = { 0xFE80, 0, 0, 0x0B } };
static const esp_ip6_addr_t s_ip6_b_global = { .addr = { 0x20010DB8, 0, 0, 0x0B } };
static const esp_ip6_addr_t s_ip6_foreign = { .addr = { 0x20010DB8, 0, 0, 0xF00 } };

static bool packet_contains_rdata(const uint8_t *packet, size_t len, const void *addr, size_t addr_len)
{
    // Record data: RDLENGTH, then the address
    uint8_t rdata[2 + sizeof(esp_ip6_addr_t)] = { 0, (uint8_t)addr_len };
    memcpy(&rdata[2], addr, addr_len);
    for (size_t i = MDNS_HEAD_LEN; i + 2 + addr_len <= len; i++) {
        if (memcmp(&packet[i], rdata, 2 + addr_len) == 0) {
            return true;
        }
    }
    return false;
}

static bool packet_contains_ip4(const uint8_t *packet, size_t len, uint32_t ip4)
{
    return packet_contains_rdata(packet, len, &ip4, sizeof(ip4));
}

static bool packet_contains_ip6(const uint8_t *packet, size_t len, const esp_ip6_addr_t *ip6)
{
    return packet_contains_rdata(packet, len, ip6->addr, sizeof(ip6->addr));
}

static mdns_host_item_t *find_delegated_host(const char *hostname)
{
    for (mdns_host_item_t *host = mdns_priv_get_hosts(); host != NULL; host = host->next) {
        if (host->hostname && strcmp(host->hostname, hostname) == 0) {
            return host;
        }
    }
    return NULL;
}

// Register netif A and B with their addresses, and add a delegated host that has the addresses of
// each netif and a foreign address, for IPv4 and IPv6
static void add_alias_of_netifs_a_and_b(mdns_if_t *slot_a, mdns_if_t *slot_b)
{
    mdns_ip_addr_t addrs[8] = {};
    const uint32_t ip4s[] = { ALIAS_IP_A, ALIAS_IP_B, ALIAS_IP_FOREIGN };
    const esp_ip6_addr_t *ip6s[] = { &s_ip6_a_link_local, &s_ip6_a_global, &s_ip6_b_link_local, &s_ip6_b_global,
                                     &s_ip6_foreign
                                   };
    size_t n = 0;
    for (size_t i = 0; i < sizeof(ip4s) / sizeof(ip4s[0]); i++, n++) {
        addrs[n].addr.type = ESP_IPADDR_TYPE_V4;
        addrs[n].addr.u_addr.ip4.addr = ip4s[i];
    }
    for (size_t i = 0; i < sizeof(ip6s) / sizeof(ip6s[0]); i++, n++) {
        addrs[n].addr.type = ESP_IPADDR_TYPE_V6;
        addrs[n].addr.u_addr.ip6 = *ip6s[i];
    }
    for (size_t i = 0; i + 1 < n; i++) {
        addrs[i].next = &addrs[i + 1];
    }

    TEST_ASSERT_TRUE(mdns_test_netif_set_ip4(test_netif_a(), ALIAS_IP_A));
    TEST_ASSERT_TRUE(mdns_test_netif_set_ip4(test_netif_b(), ALIAS_IP_B));
    TEST_ASSERT_TRUE(mdns_test_netif_set_ip6(test_netif_a(), &s_ip6_a_link_local, &s_ip6_a_global));
    TEST_ASSERT_TRUE(mdns_test_netif_set_ip6(test_netif_b(), &s_ip6_b_link_local, &s_ip6_b_global));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_a()));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_b()));
    *slot_a = find_netif_slot(test_netif_a());
    *slot_b = find_netif_slot(test_netif_b());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, *slot_a);
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, *slot_b);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_delegate_hostname_add(ALIAS_HOSTNAME, &addrs[0]));
    TEST_ASSERT_NOT_NULL(find_delegated_host(ALIAS_HOSTNAME));
}

// Pair netif A and B, and mark them as duplicates (on the same subnet) if requested
static void pair_netifs_a_and_b(mdns_if_t slot_a, mdns_if_t slot_b, bool duplicate)
{
    mdns_test_netif_pair(slot_a, slot_b);
    TEST_ASSERT_EQUAL(slot_b, mdns_priv_netif_get_other_interface(slot_a));
    if (duplicate) {
        // This is what the receiver does if it sees our own packet on the other interface
        mdns_priv_pcb_set_duplicate(slot_a);
    }
    TEST_ASSERT_EQUAL(duplicate, mdns_priv_pcb_check_for_duplicates(slot_a));
    TEST_ASSERT_EQUAL(duplicate, mdns_priv_pcb_check_for_duplicates(slot_b));
}

// Send an answer of the given type for the delegated host on an interface and return the number
// of answers in the packet
static uint16_t send_alias_answer(mdns_if_t slot, uint16_t type, mdns_ip_protocol_t ip_protocol)
{
    mdns_tx_packet_t *packet = mdns_priv_alloc_packet(slot, ip_protocol);
    TEST_ASSERT_NOT_NULL(packet);
    TEST_ASSERT_TRUE(mdns_priv_create_answer(&packet->answers, type, NULL,
                                             find_delegated_host(ALIAS_HOSTNAME), false, false));

    mdns_test_tx_capture_clear();
    mdns_priv_dispatch_tx_packet(packet);
    mdns_priv_free_tx_packet(packet);

    TEST_ASSERT_EQUAL_size_t(1, mdns_test_tx_capture_count());
    const uint8_t *pkt = mdns_test_tx_capture_data();
    return ((uint16_t)pkt[MDNS_HEAD_ANSWERS_OFFSET] << 8) | pkt[MDNS_HEAD_ANSWERS_OFFSET + 1];
}

// Send an A answer for the delegated host on an interface and check the addresses in it. The
// foreign address is always expected. If other_ip is 0, both netif addresses are expected,
// otherwise other_ip must be missing.
static void assert_alias_answer(mdns_if_t slot, uint32_t own_ip, uint32_t other_ip)
{
    const uint16_t answers = send_alias_answer(slot, MDNS_TYPE_A, MDNS_IP_PROTOCOL_V4);
    const uint8_t *pkt = mdns_test_tx_capture_data();
    const size_t pkt_len = mdns_test_tx_capture_len();
    TEST_ASSERT_TRUE(packet_contains_ip4(pkt, pkt_len, own_ip));
    TEST_ASSERT_TRUE(packet_contains_ip4(pkt, pkt_len, ALIAS_IP_FOREIGN));
    if (other_ip == 0) {
        TEST_ASSERT_EQUAL_UINT16(3, answers);
    } else {
        TEST_ASSERT_EQUAL_UINT16(2, answers);
        TEST_ASSERT_FALSE(packet_contains_ip4(pkt, pkt_len, other_ip));
    }
}

// Send an AAAA answer for the delegated host on an interface and check the addresses in it. Both
// addresses of the interface and the foreign address are always expected, the global address of
// the other interface never. If duplicate is set, the link-local address of the other interface
// is expected too, otherwise it must be missing.
static void assert_alias_answer_aaaa(mdns_if_t slot, const esp_ip6_addr_t *own_link_local, const esp_ip6_addr_t *own_global,
                                     const esp_ip6_addr_t *other_link_local, const esp_ip6_addr_t *other_global,
                                     bool duplicate)
{
    const uint16_t answers = send_alias_answer(slot, MDNS_TYPE_AAAA, MDNS_IP_PROTOCOL_V6);
    const uint8_t *pkt = mdns_test_tx_capture_data();
    const size_t pkt_len = mdns_test_tx_capture_len();
    TEST_ASSERT_TRUE(packet_contains_ip6(pkt, pkt_len, own_link_local));
    TEST_ASSERT_TRUE(packet_contains_ip6(pkt, pkt_len, own_global));
    TEST_ASSERT_TRUE(packet_contains_ip6(pkt, pkt_len, &s_ip6_foreign));
    TEST_ASSERT_FALSE(packet_contains_ip6(pkt, pkt_len, other_global));
    TEST_ASSERT_EQUAL(duplicate, packet_contains_ip6(pkt, pkt_len, other_link_local));
    TEST_ASSERT_EQUAL_UINT16(duplicate ? 4 : 3, answers);
}

// A delegated hostname used as an alias of this device has the addresses of the own netifs. An
// answer sent on one netif must not contain the address of another own netif. Addresses that
// belong to no own netif are answered on every netif.
static void test_delegated_host_answers_own_netif_address_only_on_that_netif(void)
{
    mdns_if_t slot_a;
    mdns_if_t slot_b;
    add_alias_of_netifs_a_and_b(&slot_a, &slot_b);

    assert_alias_answer(slot_a, ALIAS_IP_A, ALIAS_IP_B);
    assert_alias_answer(slot_b, ALIAS_IP_B, ALIAS_IP_A);
}

// Paired interfaces (like the predefined STA and ETH) are not on the same subnet unless one of
// them is marked as duplicate. Then the address of the other one is not valid either.
static void test_delegated_host_paired_netifs_not_duplicate(void)
{
    mdns_if_t slot_a;
    mdns_if_t slot_b;
    add_alias_of_netifs_a_and_b(&slot_a, &slot_b);
    pair_netifs_a_and_b(slot_a, slot_b, false);

    assert_alias_answer(slot_a, ALIAS_IP_A, ALIAS_IP_B);
    assert_alias_answer(slot_b, ALIAS_IP_B, ALIAS_IP_A);
}

// Paired interfaces on the same subnet: as for the self host, the address of the other interface
// is valid too.
static void test_delegated_host_paired_netifs_duplicate(void)
{
    mdns_if_t slot_a;
    mdns_if_t slot_b;
    add_alias_of_netifs_a_and_b(&slot_a, &slot_b);
    pair_netifs_a_and_b(slot_a, slot_b, true);

    assert_alias_answer(slot_a, ALIAS_IP_A, 0);
    assert_alias_answer(slot_b, ALIAS_IP_B, 0);
}

// The same for IPv6: an AAAA answer has both addresses of the interface it is sent on, but no
// address of the other netif
static void test_delegated_host_aaaa_answers_own_netif_address_only_on_that_netif(void)
{
    mdns_if_t slot_a;
    mdns_if_t slot_b;
    add_alias_of_netifs_a_and_b(&slot_a, &slot_b);

    assert_alias_answer_aaaa(slot_a, &s_ip6_a_link_local, &s_ip6_a_global, &s_ip6_b_link_local, &s_ip6_b_global, false);
    assert_alias_answer_aaaa(slot_b, &s_ip6_b_link_local, &s_ip6_b_global, &s_ip6_a_link_local, &s_ip6_a_global, false);
}

static void test_delegated_host_aaaa_paired_netifs_not_duplicate(void)
{
    mdns_if_t slot_a;
    mdns_if_t slot_b;
    add_alias_of_netifs_a_and_b(&slot_a, &slot_b);
    pair_netifs_a_and_b(slot_a, slot_b, false);

    assert_alias_answer_aaaa(slot_a, &s_ip6_a_link_local, &s_ip6_a_global, &s_ip6_b_link_local, &s_ip6_b_global, false);
    assert_alias_answer_aaaa(slot_b, &s_ip6_b_link_local, &s_ip6_b_global, &s_ip6_a_link_local, &s_ip6_a_global, false);
}

// As for the self host, of the other interface of a duplicate pair only the link-local address
// is valid
static void test_delegated_host_aaaa_paired_netifs_duplicate(void)
{
    mdns_if_t slot_a;
    mdns_if_t slot_b;
    add_alias_of_netifs_a_and_b(&slot_a, &slot_b);
    pair_netifs_a_and_b(slot_a, slot_b, true);

    assert_alias_answer_aaaa(slot_a, &s_ip6_a_link_local, &s_ip6_a_global, &s_ip6_b_link_local, &s_ip6_b_global, true);
    assert_alias_answer_aaaa(slot_b, &s_ip6_b_link_local, &s_ip6_b_global, &s_ip6_a_link_local, &s_ip6_a_global, true);
}

void run_unity_tests(void)
{
    UNITY_BEGIN();
    // Runs first, see the test.
    RUN_TEST(test_netif_init_clears_duplicate_interfaces);
    RUN_TEST(test_unregister_netif_resets_interface);
    RUN_TEST(test_pcb_enable_disable_cycles_are_balanced);
    RUN_TEST(test_pcb_protocols_are_independent);
    RUN_TEST(test_pcb_repeated_enable_and_disable_do_not_unbalance);
    RUN_TEST(test_pcb_failed_init_leaves_interface_off_and_retries);
    RUN_TEST(test_pcb_unregister_with_one_protocol_enabled);
    RUN_TEST(test_pcb_deinit_leaves_every_enabled_interface);
    RUN_TEST(test_pcb_netif_deinit_disables_all_interfaces);
    RUN_TEST(test_pcb_cycles_do_not_leak_memory);
    RUN_TEST(test_delegated_host_answers_own_netif_address_only_on_that_netif);
    RUN_TEST(test_delegated_host_paired_netifs_not_duplicate);
    RUN_TEST(test_delegated_host_paired_netifs_duplicate);
    RUN_TEST(test_delegated_host_aaaa_answers_own_netif_address_only_on_that_netif);
    RUN_TEST(test_delegated_host_aaaa_paired_netifs_not_duplicate);
    RUN_TEST(test_delegated_host_aaaa_paired_netifs_duplicate);
    UNITY_END();
}
