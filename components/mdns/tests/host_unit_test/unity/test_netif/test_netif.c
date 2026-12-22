/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stddef.h>
#include <stdint.h>

#include "esp_netif_test.h"
#include "esp_netif_types.h"
#include "mdns.h"
#include "mdns_mem_caps.h"
#include "mdns_mem_caps_test.h"
#include "mdns_netif.h"
#include "mdns_networking.h"
#include "mdns_networking_test.h"
#include "mdns_pcb.h"
#include "mdns_private.h"
#include "unity.h"
#include "unity_internals.h"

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
    mdns_priv_pcb_deinit();
    mdns_unregister_netif(test_netif_a());
    mdns_unregister_netif(test_netif_b());
    mdns_test_networking_track_ready(false);
    mdns_test_set_ifkey_netif(NULL);
}

void setup_cmock(void)
{
    // The predefined interface has no netif unless a test sets one
    mdns_test_set_ifkey_netif(NULL);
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

// ----------------- Predefined interface tests -----------------

static void test_predefined_netif_is_not_used_after_it_is_destroyed(void)
{
    mdns_test_networking_track_ready(true);
    mdns_test_set_ifkey_netif(test_netif_a());
    mdns_if_t slot = mdns_priv_get_if_from_netif(test_netif_a());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, slot);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(slot, MDNS_IP_PROTOCOL_V6);

    // The interface leaves the multicast groups through the netif
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V6);
    TEST_ASSERT_EQUAL_PTR(test_netif_a(), mdns_test_networking_deinit_netif(slot, MDNS_IP_PROTOCOL_V4));
    TEST_ASSERT_EQUAL_PTR(test_netif_a(), mdns_test_networking_deinit_netif(slot, MDNS_IP_PROTOCOL_V6));

    // The application destroys the netif
    mdns_test_set_ifkey_netif(NULL);
    TEST_ASSERT_NULL(mdns_priv_get_esp_netif(slot));

    // The application creates a new netif with the same key
    mdns_test_set_ifkey_netif(test_netif_b());
    TEST_ASSERT_EQUAL_PTR(test_netif_b(), mdns_priv_get_esp_netif(slot));
    TEST_ASSERT_EQUAL(slot, mdns_priv_get_if_from_netif(test_netif_b()));
    TEST_ASSERT_EQUAL(MDNS_MAX_INTERFACES, mdns_priv_get_if_from_netif(test_netif_a()));
}

static void test_predefined_netif_never_enabled_is_not_used_after_it_is_destroyed(void)
{
    // The first lookup finds the netif, as in mdns_init()
    mdns_test_set_ifkey_netif(test_netif_a());
    mdns_if_t slot = mdns_priv_get_if_from_netif(test_netif_a());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, slot);

    mdns_test_set_ifkey_netif(NULL);
    TEST_ASSERT_NULL(mdns_priv_get_esp_netif(slot));
}

static void test_only_predefined_netif_is_reported_as_destroyed(void)
{
    mdns_test_networking_track_ready(true);
    mdns_test_set_ifkey_netif(test_netif_a());
    mdns_if_t predefined = mdns_priv_get_if_from_netif(test_netif_a());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, predefined);
    TEST_ASSERT_FALSE(mdns_priv_netif_is_destroyed(predefined));
    mdns_test_set_ifkey_netif(NULL);
    TEST_ASSERT_TRUE(mdns_priv_netif_is_destroyed(predefined));

    // Disabling one protocol of a registered netif clears its slot, but the other protocol still runs,
    // so its packets must not be dropped
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_netif(test_netif_b()));
    mdns_if_t registered = find_netif_slot(test_netif_b());
    mdns_priv_pcb_enable(registered, MDNS_IP_PROTOCOL_V4);
    mdns_priv_pcb_enable(registered, MDNS_IP_PROTOCOL_V6);
    mdns_priv_pcb_disable(registered, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_TRUE(mdns_priv_if_ready(registered, MDNS_IP_PROTOCOL_V6));
    TEST_ASSERT_FALSE(mdns_priv_netif_is_destroyed(registered));
}

static void test_register_rejects_predefined_netif(void)
{
    mdns_test_networking_track_ready(true);
    mdns_test_set_ifkey_netif(test_netif_a());
    mdns_if_t slot = mdns_priv_get_if_from_netif(test_netif_a());
    TEST_ASSERT_LESS_THAN(MDNS_MAX_INTERFACES, slot);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, mdns_register_netif(test_netif_a()));
    // Disabling the interface does not change that
    mdns_priv_pcb_disable(slot, MDNS_IP_PROTOCOL_V4);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, mdns_register_netif(test_netif_a()));
    // It was not registered, so there is nothing to unregister
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, mdns_unregister_netif(test_netif_a()));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, mdns_register_netif(NULL));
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
    RUN_TEST(test_predefined_netif_is_not_used_after_it_is_destroyed);
    RUN_TEST(test_predefined_netif_never_enabled_is_not_used_after_it_is_destroyed);
    RUN_TEST(test_only_predefined_netif_is_reported_as_destroyed);
    RUN_TEST(test_register_rejects_predefined_netif);
    UNITY_END();
}
