/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <stddef.h>
#include <stdint.h>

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
    mdns_test_networking_track_ready(false);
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

void run_unity_tests(void)
{
    UNITY_BEGIN();
    // Runs first, see the test.
    RUN_TEST(test_netif_init_clears_duplicate_interfaces);
    RUN_TEST(test_unregister_netif_resets_interface);
    UNITY_END();
}
