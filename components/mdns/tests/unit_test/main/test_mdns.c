/*
 * SPDX-FileCopyrightText: 2022-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */

#include <string.h>
#include "mdns.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "lwip/igmp.h"
#include "lwip/mld6.h"
#include "unity.h"
#include "test_utils.h"

#include "unity_fixture.h"
#include "memory_checks.h"

#define MDNS_HOSTNAME "test-hostname"
#define MDNS_DELEGATE_HOSTNAME "delegate-hostname"
#define MDNS_INSTANCE "test-instance"
#define MDNS_SERVICE_NAME  "_http"
#define MDNS_SERVICE_PROTO "_tcp"
#define MDNS_SERVICE_SUBTYPE "_printer"
#define MDNS_SERVICE_PORT   80

TEST_GROUP(mdns);

TEST_SETUP(mdns)
{
    test_utils_record_free_mem();
    TEST_ESP_OK(test_utils_set_leak_level(0, ESP_LEAK_TYPE_CRITICAL, ESP_COMP_LEAK_GENERAL));
}

TEST_TEAR_DOWN(mdns)
{
    test_utils_finish_and_evaluate_leaks(32, 64);
}

static void yield_to_all_priorities(void)
{
    // Lower the test-task priority before testing to ensure other tasks got executed on forced context switch
    size_t test_task_prio_before = uxTaskPriorityGet(NULL);
    vTaskPrioritySet(NULL, tskIDLE_PRIORITY);
    taskYIELD(); // Let the RTOS to switch context
    vTaskPrioritySet(NULL, test_task_prio_before);
}

typedef struct {
    size_t count;
    char hostname[MDNS_NAME_BUF_LEN];
} hostname_changed_callback_context_t;

static void hostname_changed_callback(const char *hostname, void *arg)
{
    hostname_changed_callback_context_t *context = arg;

    ++context->count;
    strncpy(context->hostname, hostname, sizeof(context->hostname));
    context->hostname[sizeof(context->hostname) - 1] = '\0';
}

static void instance_renamed_callback(const char *service_type, const char *proto, const char *hostname,
                                      const char *old_instance, const char *new_instance, void *arg)
{
    size_t *count = arg;

    ++*count;
}

TEST(mdns, api_fails_with_invalid_state)
{
    TEST_ASSERT_NOT_EQUAL(ESP_OK, mdns_init());
    TEST_ASSERT_NOT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, mdns_instance_name_set(MDNS_INSTANCE));
    TEST_ASSERT_NOT_EQUAL(ESP_OK, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, mdns_register_hostname_changed_callback(hostname_changed_callback, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, mdns_register_instance_renamed_callback(instance_renamed_callback, NULL));
}

TEST(mdns, init_deinit)
{
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    yield_to_all_priorities(); // Make sure that mdns task has executed to complete initialization
    mdns_free();
    esp_event_loop_delete_default();
}

TEST(mdns, hostname_changed_callback)
{
    hostname_changed_callback_context_t context = { 0 };

    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, mdns_register_hostname_changed_callback(NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_hostname_changed_callback(hostname_changed_callback, &context));

    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    yield_to_all_priorities();
    TEST_ASSERT_EQUAL_UINT(1, context.count);
    TEST_ASSERT_EQUAL_STRING(MDNS_HOSTNAME, context.hostname);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    yield_to_all_priorities();
    TEST_ASSERT_EQUAL_UINT(1, context.count);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set("renamed-hostname"));
    yield_to_all_priorities();
    TEST_ASSERT_EQUAL_UINT(2, context.count);
    TEST_ASSERT_EQUAL_STRING("renamed-hostname", context.hostname);

    mdns_free();
    esp_event_loop_delete_default();
}

TEST(mdns, instance_renamed_callback)
{
    size_t count = 0;

    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, mdns_register_instance_renamed_callback(NULL, NULL));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_instance_renamed_callback(instance_renamed_callback, &count));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_register_instance_renamed_callback(instance_renamed_callback, &count));

    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_instance_name_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, "renamed-instance"));
    yield_to_all_priorities();
    TEST_ASSERT_EQUAL_UINT(0, count);

    mdns_free();
    esp_event_loop_delete_default();
}

TEST(mdns, boolean_txt_null_value)
{
    mdns_result_t *results = NULL;
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));

    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, NULL, 0));

    mdns_txt_item_t txt_data[] = {
        {"bool", NULL},
        {"key", "value"},
    };
    const size_t txt_data_count = sizeof(txt_data) / sizeof(txt_data[0]);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_txt_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, txt_data, txt_data_count));
    yield_to_all_priorities();

    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_NOT_EQUAL(NULL, results->txt);
    TEST_ASSERT_EQUAL(txt_data_count, results->txt_count);

    bool found_bool = false;
    for (size_t i = 0; i < results->txt_count; ++i) {
        if (strcmp(results->txt[i].key, "bool") == 0) {
            TEST_ASSERT_NOT_EQUAL(NULL, results->txt_value_len);
            TEST_ASSERT_EQUAL_UINT8(0, results->txt_value_len[i]);
            found_bool = true;
        }
    }
    TEST_ASSERT_TRUE(found_bool);
    mdns_query_results_free(results);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_remove(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO));
    mdns_free();
    esp_event_loop_delete_default();
}

TEST(mdns, api_fails_with_expected_err)
{
    mdns_txt_item_t serviceTxtData[CONFIG_MDNS_MAX_SERVICES] = { {NULL, NULL},
    };
    mdns_ip_addr_t addr;
    addr.addr.type = ESP_IPADDR_TYPE_V4;
    addr.addr.u_addr.ip4.addr = esp_ip4addr_aton("127.0.0.1");
    addr.next = NULL;
    for (int i = 0; i < CONFIG_MDNS_MAX_SERVICES; ++i) {
        serviceTxtData[i].key = "Key";
        serviceTxtData[i].value = "Value";
    }
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());

    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_delegate_hostname_add(MDNS_DELEGATE_HOSTNAME, &addr));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_TRUE(mdns_hostname_exists(MDNS_DELEGATE_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_instance_name_set(MDNS_INSTANCE));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, serviceTxtData, CONFIG_MDNS_MAX_SERVICES));
    TEST_ASSERT_FALSE(mdns_service_exists(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add_for_host(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME,
                                                        MDNS_SERVICE_PORT, serviceTxtData, CONFIG_MDNS_MAX_SERVICES));
    TEST_ASSERT_TRUE(mdns_service_exists(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_txt_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, serviceTxtData, CONFIG_MDNS_MAX_SERVICES));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_txt_item_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, "key1", "value1"));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_txt_item_remove(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, "key1"));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_port_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 8080));
    yield_to_all_priorities();  // to remove the service with the updated txt records
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_remove(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO));
    yield_to_all_priorities();  // Make sure that mdns task has executed to remove the service

    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_delegate_hostname_remove(MDNS_DELEGATE_HOSTNAME));
    yield_to_all_priorities();  // Make sure that mdns task has executed to remove the hostname
    TEST_ASSERT_FALSE(mdns_service_exists(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_remove_all());
    yield_to_all_priorities();  // Make sure that mdns task has executed to remove all services

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, mdns_service_port_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 8080));

    mdns_free();
    esp_event_loop_delete_default();
}

TEST(mdns, query_api_fails_with_expected_err)
{
    mdns_result_t *results = NULL;
    esp_ip6_addr_t addr6;
    esp_ip4_addr_t addr4;
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());

    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    // check it is not possible to register a service or set an instance without configuring the hostname
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, mdns_instance_name_set(MDNS_INSTANCE));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    // hostname is set, now adding a service and instance should succeed
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, NULL, 0));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_instance_name_set(MDNS_INSTANCE));

    TEST_ASSERT_EQUAL(ESP_OK, mdns_query_ptr(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 10, CONFIG_MDNS_MAX_SERVICES,  &results));
    mdns_query_results_free(results);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_query_srv(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 10, &results));
    mdns_query_results_free(results);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_query_txt(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 10, &results));
    mdns_query_results_free(results);

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, mdns_query_a(MDNS_HOSTNAME, 10, &addr4));
    mdns_query_results_free(results);

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, mdns_query_aaaa(MDNS_HOSTNAME, 10, &addr6));
    mdns_query_results_free(results);

    mdns_free();
    esp_event_loop_delete_default();
}

TEST(mdns, add_remove_service)
{
    mdns_result_t *results = NULL;
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT, NULL, 0));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL_STRING(MDNS_INSTANCE, results->instance_name);
    TEST_ASSERT_EQUAL_STRING(MDNS_SERVICE_NAME, results->service_type);
    TEST_ASSERT_EQUAL(MDNS_SERVICE_PORT, results->port);
    TEST_ASSERT_EQUAL(NULL, results->txt);
    mdns_query_results_free(results);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_subtype_add_for_host(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO,
                                                                NULL, MDNS_SERVICE_SUBTYPE));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service_with_subtype(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO,
                                                                          MDNS_SERVICE_SUBTYPE, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL_STRING(MDNS_INSTANCE, results->instance_name);
    mdns_query_results_free(results);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service_with_subtype(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO,
                                                                          "_unknown", 1, &results));
    TEST_ASSERT_EQUAL(NULL, results);

    // Update service properties: port
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_port_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_SERVICE_PORT + 1));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL(MDNS_SERVICE_PORT + 1, results->port);
    mdns_query_results_free(results);

    // Update service properties: instance
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_instance_name_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_INSTANCE "1"));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service(MDNS_INSTANCE "1", MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL_STRING(MDNS_INSTANCE "1", results->instance_name);
    mdns_query_results_free(results);

    // Update service properties: txt
    mdns_txt_item_t txt_data[] = {
        {"key1", "esp32"},
        {"key2", "value"},
        {"key3", "value3"},
    };
    const size_t txt_data_cout = sizeof(txt_data) / sizeof(txt_data[0]);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_txt_set(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, txt_data, txt_data_cout));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_NOT_EQUAL(NULL, results->txt);
    TEST_ASSERT_EQUAL(txt_data_cout, results->txt_count);
    // compare txt values by keys
    size_t matches = 0;
    for (int i = 0; i < results->txt_count; ++i)    // iterates over the results we get from mdns_lookup()
        for (int j = 0; j < txt_data_cout; ++j)     // iterates over our test records
            if (strcmp(results->txt[i].key, txt_data[j].key) == 0) {    // we compare the value only if the key matches
                TEST_ASSERT_EQUAL_STRING(results->txt[i].value, txt_data[j].value);
                ++matches;
            }
    TEST_ASSERT_EQUAL(txt_data_cout, matches);   // checks that we went over all our txt items
    mdns_query_results_free(results);

    // Now remove the service
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_remove(MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_selfhosted_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_EQUAL(NULL, results);

    mdns_free();
    esp_event_loop_delete_default();
}

TEST(mdns, add_remove_deleg_service)
{
    mdns_ip_addr_t addr;
    addr.addr.type = ESP_IPADDR_TYPE_V4;
    addr.addr.u_addr.ip4.addr = esp_ip4addr_aton("127.0.0.1");
    addr.next = NULL;
    mdns_result_t *results = NULL;
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());
    TEST_ASSERT_EQUAL(ESP_OK, mdns_hostname_set(MDNS_HOSTNAME));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_delegate_hostname_add(MDNS_DELEGATE_HOSTNAME, &addr));

    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_add_for_host(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME, MDNS_SERVICE_PORT, NULL, 0));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_delegated_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL_STRING(MDNS_INSTANCE, results->instance_name);
    TEST_ASSERT_EQUAL_STRING(MDNS_SERVICE_NAME, results->service_type);
    TEST_ASSERT_EQUAL(MDNS_SERVICE_PORT, results->port);
    TEST_ASSERT_EQUAL(NULL, results->txt);
    mdns_query_results_free(results);

    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_subtype_add_for_host(MDNS_INSTANCE, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO,
                                                                MDNS_DELEGATE_HOSTNAME, MDNS_SERVICE_SUBTYPE));
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_delegated_service_with_subtype(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO,
                                                                         MDNS_SERVICE_SUBTYPE, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL_STRING(MDNS_INSTANCE, results->instance_name);
    mdns_query_results_free(results);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_delegated_service_with_subtype(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO,
                                                                         "_unknown", 1, &results));
    TEST_ASSERT_EQUAL(NULL, results);

    // Update service properties: port
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_port_set_for_host(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME, MDNS_SERVICE_PORT + 1));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_delegated_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL(MDNS_SERVICE_PORT + 1, results->port);
    mdns_query_results_free(results);

    // Update service properties: instance
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_instance_name_set_for_host(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME, MDNS_INSTANCE "1"));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_delegated_service(MDNS_INSTANCE "1", MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_EQUAL_STRING(MDNS_INSTANCE "1", results->instance_name);
    mdns_query_results_free(results);

    // Update service properties: txt
    mdns_txt_item_t txt_data[] = {
        {"key1", "esp32"},
        {"key2", "value"},
    };
    const size_t txt_data_cout = sizeof(txt_data) / sizeof(txt_data[0]);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_txt_set_for_host(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME, txt_data, txt_data_cout));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_delegated_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_NOT_EQUAL(NULL, results);
    TEST_ASSERT_NOT_EQUAL(NULL, results->txt);
    TEST_ASSERT_EQUAL(txt_data_cout, results->txt_count);
    // compare txt values by keys
    size_t matches = 0;
    for (int i = 0; i < results->txt_count; ++i)    // iterates over the results we get from mdns_lookup()
        for (int j = 0; j < txt_data_cout; ++j)     // iterates over our test records
            if (strcmp(results->txt[i].key, txt_data[j].key) == 0) {    // we compare the value only if the key matches
                TEST_ASSERT_EQUAL_STRING(results->txt[i].value, txt_data[j].value);
                ++matches;
            }
    TEST_ASSERT_EQUAL(txt_data_cout, matches);   // checks that we went over all our txt items
    mdns_query_results_free(results);

    // Now remove the service
    TEST_ASSERT_EQUAL(ESP_OK, mdns_service_remove_for_host(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, MDNS_DELEGATE_HOSTNAME));
    yield_to_all_priorities();  // Make sure that mdns task has executed to add the hostname
    TEST_ASSERT_EQUAL(ESP_OK, mdns_lookup_delegated_service(NULL, MDNS_SERVICE_NAME, MDNS_SERVICE_PROTO, 1, &results));
    TEST_ASSERT_EQUAL(NULL, results);

    mdns_free();
    esp_event_loop_delete_default();
}
#if CONFIG_MDNS_PREDEF_NETIF_ETH
typedef struct {
    esp_netif_driver_base_t base;
} test_netif_driver_t;

static esp_err_t test_netif_transmit(void *handle, void *buffer, size_t len)
{
    return ESP_OK;
}

static void test_netif_free_rx_buffer(void *handle, void *buffer)
{
}

static esp_err_t test_netif_post_attach(esp_netif_t *esp_netif, void *args)
{
    test_netif_driver_t *driver = args;
    driver->base.netif = esp_netif;
    const esp_netif_driver_ifconfig_t ifconfig = {
        .handle = driver,
        .transmit = test_netif_transmit,
        .driver_free_rx_buffer = test_netif_free_rx_buffer,
    };
    return esp_netif_set_driver_config(esp_netif, &ifconfig);
}

/**
 * Creates an Ethernet netif that discards all output, and sets it up.
 * The netif has the key of the predefined Ethernet interface, so that mDNS serves it without
 * mdns_register_netif().
 */
static esp_netif_t *test_netif_create(test_netif_driver_t *driver)
{
    esp_netif_inherent_config_t base_cfg = ESP_NETIF_INHERENT_DEFAULT_ETH();
    base_cfg.flags = 0;
    base_cfg.if_key = "ETH_DEF";
    const esp_netif_config_t cfg = {
        .base = &base_cfg,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
    };
    esp_netif_t *esp_netif = esp_netif_new(&cfg);
    TEST_ASSERT_NOT_NULL(esp_netif);
    driver->base.post_attach = test_netif_post_attach;
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_attach(esp_netif, driver));
    esp_netif_action_start(esp_netif, NULL, 0, NULL);
    esp_netif_action_connected(esp_netif, NULL, 0, NULL);
    TEST_ASSERT_TRUE(esp_netif_is_netif_up(esp_netif));
    return esp_netif;
}

static void test_netif_destroy(esp_netif_t *esp_netif)
{
    esp_netif_action_stop(esp_netif, NULL, 0, NULL);
    esp_netif_destroy(esp_netif);
}

typedef struct {
    esp_netif_t *esp_netif;
    bool ip4_member;
    bool ip6_member;
} mdns_group_state_t;

static esp_err_t read_mdns_group_state(void *ctx)
{
    mdns_group_state_t *state = ctx;
    struct netif *netif = esp_netif_get_netif_impl(state->esp_netif);
    state->ip4_member = false;
    state->ip6_member = false;
#ifdef CONFIG_LWIP_IPV4
    ip4_addr_t ip4_group;
    IP4_ADDR(&ip4_group, 224, 0, 0, 251);
    state->ip4_member = igmp_lookfor_group(netif, &ip4_group) != NULL;
#endif
#ifdef CONFIG_LWIP_IPV6
    ip6_addr_t ip6_group;
    IP6_ADDR(&ip6_group, PP_HTONL(0xff020000), 0, 0, PP_HTONL(0x000000fb));
    ip6_addr_assign_zone(&ip6_group, IP6_MULTICAST, netif);
    state->ip6_member = mld6_lookfor_group(netif, &ip6_group) != NULL;
#endif
    return ESP_OK;
}

/**
 * Asserts whether the netif is a member of the mDNS group of each IP version
 */
static void assert_mdns_groups(esp_netif_t *esp_netif, bool ip4_member, bool ip6_member)
{
    mdns_group_state_t state = { .esp_netif = esp_netif };
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_tcpip_exec(read_mdns_group_state, &state));
#ifdef CONFIG_LWIP_IPV4
    TEST_ASSERT_EQUAL(ip4_member, state.ip4_member);
#endif
#ifdef CONFIG_LWIP_IPV6
    TEST_ASSERT_EQUAL(ip6_member, state.ip6_member);
#endif
}

/**
 * Posts the action to the mDNS task and waits for the task to perform it
 */
static void test_netif_action(esp_netif_t *esp_netif, mdns_event_actions_t action)
{
    TEST_ASSERT_EQUAL(ESP_OK, mdns_netif_action(esp_netif, action));
    vTaskDelay(pdMS_TO_TICKS(100));
}

TEST(mdns, leave_group_of_each_disabled_protocol)
{
    test_netif_driver_t driver = {};
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    esp_netif_t *esp_netif = test_netif_create(&driver);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());

    test_netif_action(esp_netif, MDNS_EVENT_ENABLE_IP4 | MDNS_EVENT_ENABLE_IP6);
    assert_mdns_groups(esp_netif, true, true);
    test_netif_action(esp_netif, MDNS_EVENT_DISABLE_IP4);
    assert_mdns_groups(esp_netif, false, true);
    test_netif_action(esp_netif, MDNS_EVENT_DISABLE_IP6);
    assert_mdns_groups(esp_netif, false, false);

    test_netif_action(esp_netif, MDNS_EVENT_ENABLE_IP4 | MDNS_EVENT_ENABLE_IP6);
    assert_mdns_groups(esp_netif, true, true);
    test_netif_action(esp_netif, MDNS_EVENT_DISABLE_IP6);
    assert_mdns_groups(esp_netif, true, false);
    test_netif_action(esp_netif, MDNS_EVENT_DISABLE_IP4);
    assert_mdns_groups(esp_netif, false, false);

    mdns_free();
    test_netif_destroy(esp_netif);
    esp_event_loop_delete_default();
}

TEST(mdns, leave_groups_of_netif_that_is_down)
{
    test_netif_driver_t driver = {};
    test_case_uses_tcpip();
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    esp_netif_t *esp_netif = test_netif_create(&driver);
    TEST_ASSERT_EQUAL(ESP_OK, mdns_init());

    test_netif_action(esp_netif, MDNS_EVENT_ENABLE_IP4 | MDNS_EVENT_ENABLE_IP6);
    assert_mdns_groups(esp_netif, true, true);
    esp_netif_action_disconnected(esp_netif, NULL, 0, NULL);
    TEST_ASSERT_FALSE(esp_netif_is_netif_up(esp_netif));
    test_netif_action(esp_netif, MDNS_EVENT_DISABLE_IP4 | MDNS_EVENT_DISABLE_IP6);
    assert_mdns_groups(esp_netif, false, false);

    mdns_free();
    test_netif_destroy(esp_netif);
    esp_event_loop_delete_default();
}
#endif // CONFIG_MDNS_PREDEF_NETIF_ETH

TEST_GROUP_RUNNER(mdns)
{
    RUN_TEST_CASE(mdns, api_fails_with_invalid_state)
    RUN_TEST_CASE(mdns, api_fails_with_expected_err)
    RUN_TEST_CASE(mdns, query_api_fails_with_expected_err)
    RUN_TEST_CASE(mdns, init_deinit)
    RUN_TEST_CASE(mdns, instance_renamed_callback)
    RUN_TEST_CASE(mdns, add_remove_service)
    RUN_TEST_CASE(mdns, add_remove_deleg_service)
    RUN_TEST_CASE(mdns, boolean_txt_null_value)
#if CONFIG_MDNS_PREDEF_NETIF_ETH
    RUN_TEST_CASE(mdns, leave_group_of_each_disabled_protocol)
    RUN_TEST_CASE(mdns, leave_groups_of_netif_that_is_down)
#endif

}

void app_main(void)
{
    UNITY_MAIN(mdns);
}
