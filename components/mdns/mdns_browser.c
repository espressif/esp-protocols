/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include "mdns_private.h"
#include "mdns_browser.h"
#include "mdns_mem_caps.h"
#include "mdns_debug.h"
#include "mdns_utils.h"
#include "mdns_querier.h"
#include "mdns_responder.h"
#include "mdns_netif.h"
#include "mdns_pcb.h"
#include "mdns_service.h"
#include "esp_log.h"
#include "mdns_cache.h"

#define MDNS_CACHE_RECORD_BROWSE_SHARED (mdns_cache_record_mask_t) \
                                        (MDNS_CACHE_RECORD_SRV | MDNS_CACHE_RECORD_TXT | MDNS_CACHE_RECORD_ADDR)
#define MDNS_SUBTYPE_MAX_LEN 63
#define MDNS_BROWSE_QUERY_MIN_INTERVAL_US 1000000LL
#define MDNS_BROWSE_QUERY_EXTRA_ROUNDS 2

static const char *TAG = "mdns_browser";

static mdns_browse_t *s_browse;
static int64_t s_next_retry_us;

/**
 * @brief Update @ref s_next_retry_us
 */
static void update_retry_due(int64_t due_us)
{
    if (s_next_retry_us == 0 || due_us < s_next_retry_us) {
        s_next_retry_us = due_us;
    }
}

/**
 * @brief  Browse action
 */
static esp_err_t send_browse_action(mdns_action_type_t type, mdns_browse_t *browse,
                                    mdns_browse_handler_list_t *handler_item)
{
    mdns_action_t *action = NULL;

    action = (mdns_action_t *)mdns_mem_malloc(sizeof(mdns_action_t));

    if (!action) {
        HOOK_MALLOC_FAILED;
        return ESP_ERR_NO_MEM;
    }

    action->type = type;
    action->data.browse_add.browse = browse;
    action->data.browse_add.handler_item = handler_item;
    if (!mdns_priv_queue_action(action)) {
        mdns_mem_free(action);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief  Free a browse item (Not free the list).
 */
static void browse_item_free(mdns_browse_t *browse)
{
    if (!browse) {
        return;
    }

    while (browse->handlers) {
        mdns_browse_handler_list_t *item = browse->handlers;
        browse->handlers = item->next;
        mdns_mem_free(item);
    }
    mdns_mem_free(browse->instance);
    mdns_mem_free(browse->service);
    mdns_mem_free(browse->proto);
    mdns_mem_free(browse->subtype);
    mdns_mem_free(browse);
}

/**
 * @brief  Send a query packet to specific interface and protocol for browsing.
 * @return false if provided interface and protocol is not initiated, true otherwise
 */
static bool browse_send(mdns_browse_t *browse, mdns_if_t interface, mdns_ip_protocol_t ip_protocol)
{
    if (!browse || browse->state != BROWSE_RUNNING || !mdns_priv_pcb_is_inited(interface, ip_protocol)) {
        return false;
    }

    uint16_t record_type = 0;
    switch (browse->type) {
    case MDNS_BROWSE_TYPE_SERVICE:
    case MDNS_BROWSE_TYPE_RECORD_PTR:
        record_type = MDNS_TYPE_PTR;
        break;
    case MDNS_BROWSE_TYPE_RECORD_SRV:
        record_type = MDNS_TYPE_SRV;
        break;
    case MDNS_BROWSE_TYPE_RECORD_TXT:
        record_type = MDNS_TYPE_TXT;
        break;
    case MDNS_BROWSE_TYPE_RECORD_A:
        record_type = MDNS_TYPE_A;
        break;
    case MDNS_BROWSE_TYPE_RECORD_AAAA:
        record_type = MDNS_TYPE_AAAA;
        break;
    default:
        return false;
    }

    mdns_search_once_t search = {
        .type = record_type,
        .unicast = false,
        .instance = browse->instance,
        .service = browse->service,
        .proto = browse->proto,
        .subtype = browse->subtype,
        .use_cached_known_answers = true,
    };

    mdns_priv_query_send(&search, interface, ip_protocol);
    return true;
}

static void browse_send_initial(mdns_browse_t *browse, mdns_if_t interface, mdns_ip_protocol_t ip_protocol, int64_t now_us)
{
    mdns_browse_retry_t *retry = &browse->retry_items[interface][(size_t)ip_protocol];
    if (browse_send(browse, interface, ip_protocol)) {
        retry->rounds = MDNS_BROWSE_QUERY_EXTRA_ROUNDS;
        retry->due_us = now_us + MDNS_BROWSE_QUERY_MIN_INTERVAL_US;
        update_retry_due(retry->due_us);
    } else {
        retry->rounds = 0;
        retry->due_us = 0;
    }
}

void mdns_priv_browse_send_by_ip_protocol(mdns_if_t mdns_if, mdns_ip_protocol_t ip_protocol)
{
    if (mdns_if >= MDNS_MAX_INTERFACES || ip_protocol >= MDNS_IP_PROTOCOL_MAX) {
        return;
    }

    int64_t now_us = esp_timer_get_time();
    for (mdns_browse_t *browse = s_browse; browse; browse = browse->next) {
        if (browse->state == BROWSE_RUNNING) {
            browse_send_initial(browse, mdns_if, ip_protocol, now_us);
        }
    }
}

void mdns_priv_browse_free(void)
{
    s_next_retry_us = 0;
    while (s_browse) {
        mdns_browse_t *b = s_browse;
        s_browse = s_browse->next;
        browse_item_free(b);
    }
}

/**
 * @brief Check if a browse matches a given service and proto.
 */
static bool browse_matches_identity(const mdns_browse_t *browse, const char *service, const char *proto)
{
    return browse && mdns_utils_str_case_equal(browse->service, service) && mdns_utils_str_case_equal(browse->proto, proto);
}

/**
 * @brief Check if a browse matches a given service, proto, and possible subtype.
 */
static bool browse_matches_identity_with_subtype(const mdns_browse_t *browse, const char *service, const char *proto, const char *subtype)
{
    return browse_matches_identity(browse, service, proto) && mdns_utils_str_case_equal_nullable(browse->subtype, subtype);
}

/**
 * @brief Check if a browse matches a record type and its identifying names.
 */
static bool browse_match(const mdns_browse_t *browse, const char *instance, const char *service,
                         const char *proto, const char *subtype, mdns_browse_type_t type)
{
    if (!browse || browse->type != type) {
        return false;
    }

    switch (type) {
    case MDNS_BROWSE_TYPE_SERVICE:
    case MDNS_BROWSE_TYPE_RECORD_PTR:
        return mdns_utils_str_case_equal(browse->service, service)
               && mdns_utils_str_case_equal(browse->proto, proto)
               && mdns_utils_str_case_equal_nullable(browse->subtype, subtype);
    case MDNS_BROWSE_TYPE_RECORD_SRV:
    case MDNS_BROWSE_TYPE_RECORD_TXT:
        return mdns_utils_str_case_equal(browse->instance, instance)
               && mdns_utils_str_case_equal(browse->service, service)
               && mdns_utils_str_case_equal(browse->proto, proto);
    case MDNS_BROWSE_TYPE_RECORD_A:
    case MDNS_BROWSE_TYPE_RECORD_AAAA:
        return mdns_utils_str_case_equal(browse->instance, instance);
    default:
        return false;
    }
}

/**
 * @brief A stub handler when user register a `mdns_browse_notify_t` callback.
 *
 * Upon registration, the legacy callback `notify` will be transformed into a
 * `(mdns_browse_legacy_handler, (void *)notify)` handler-context pair.
 * On notification, this function will invoke the legacy callback through ((mdns_browse_notify_t)context)(result);
 *
 * @param result    Browse notification result
 * @param context   The function pointer of user's `mdns_browse_notify_t` callback
 */
static void mdns_browse_legacy_handler(mdns_result_t *result, void *context)
{
    mdns_browse_notify_t notify = (mdns_browse_notify_t)context;
    notify(result);
}

/**
 * @brief Check if two `mdns_browse_handler_list_t` items are identical.
 */
static bool browse_notifier_matches(const mdns_browse_handler_list_t *a, const mdns_browse_handler_list_t *b)
{
    return a && b && a->handler == b->handler && a->context == b->context;
}

/**
 * @brief Generate `mdns_cache_record_mask_t` from a browse item for removed records
 */
static mdns_cache_record_mask_t get_browse_record_mask(const mdns_browse_t *browse)
{
    if (!browse) {
        return MDNS_CACHE_RECORD_INVALID;
    }

    switch (browse->type) {
    case MDNS_BROWSE_TYPE_SERVICE:
    case MDNS_BROWSE_TYPE_RECORD_PTR:
        return mdns_utils_str_null_or_empty(browse->subtype) ? MDNS_CACHE_RECORD_PTR : MDNS_CACHE_RECORD_SUBTYPE;
    case MDNS_BROWSE_TYPE_RECORD_SRV:
        return MDNS_CACHE_RECORD_SRV;
    case MDNS_BROWSE_TYPE_RECORD_TXT:
        return MDNS_CACHE_RECORD_TXT;
    case MDNS_BROWSE_TYPE_RECORD_A:
        return MDNS_CACHE_RECORD_A;
    case MDNS_BROWSE_TYPE_RECORD_AAAA:
        return MDNS_CACHE_RECORD_AAAA;
    default:
        return MDNS_CACHE_RECORD_INVALID;
    }
}

/**
 * @brief Generate `mdns_cache_record_mask_t` from a browse item for `mdns_priv_cache_to_result()`
 */
static mdns_cache_record_mask_t get_browse_projection_record_mask(const mdns_browse_t *browse)
{
    mdns_cache_record_mask_t record_mask = get_browse_record_mask(browse);
    if (browse && browse->type == MDNS_BROWSE_TYPE_SERVICE) {
        record_mask |= MDNS_CACHE_RECORD_BROWSE_SHARED;
    }
    return record_mask;
}

/**
 * @brief Check if mdns is initialized and parameters for `browse_new()`, `browse_delete()`,
 *        and `browse_delete_notifier()` are valid.
 */
static esp_err_t browse_args_valid(const char *instance, const char *service, const char *proto, const char *subtype,
                                   mdns_browse_type_t type)
{
    if (!mdns_priv_is_server_init()) {
        return ESP_ERR_INVALID_STATE;
    }

    switch (type) {
    case MDNS_BROWSE_TYPE_SERVICE:
    case MDNS_BROWSE_TYPE_RECORD_PTR:
        if (mdns_utils_str_null_or_empty(service) || mdns_utils_str_null_or_empty(proto)) {
            return ESP_ERR_INVALID_ARG;
        }
        // Subtype identifier length limit defined in RFC 6763 Section 7.2
        if (!mdns_utils_str_null_or_empty(subtype) && strlen(subtype) > MDNS_SUBTYPE_MAX_LEN) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case MDNS_BROWSE_TYPE_RECORD_SRV:
    case MDNS_BROWSE_TYPE_RECORD_TXT:
        if (mdns_utils_str_null_or_empty(instance) || mdns_utils_str_null_or_empty(service)
                || mdns_utils_str_null_or_empty(proto)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    case MDNS_BROWSE_TYPE_RECORD_A:
    case MDNS_BROWSE_TYPE_RECORD_AAAA:
        if (mdns_utils_str_null_or_empty(instance)) {
            return ESP_ERR_INVALID_ARG;
        }
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    return ESP_OK;
}

bool mdns_priv_browse_has_service(const char *instance, const char *service, const char *proto,
                                  mdns_cache_record_mask_t record_mask)
{
    for (const mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it->state != BROWSE_RUNNING || !(get_browse_projection_record_mask(it) & record_mask)
                || !browse_matches_identity(it, service, proto)) {
            continue;
        }
        if (it->type == MDNS_BROWSE_TYPE_SERVICE || it->type == MDNS_BROWSE_TYPE_RECORD_PTR
                || mdns_utils_str_case_equal(it->instance, instance)) {
            return true;
        }
    }
    return false;
}

bool mdns_priv_browse_has_hostname(const char *hostname, mdns_browse_type_t type)
{
    if (type != MDNS_BROWSE_TYPE_RECORD_A && type != MDNS_BROWSE_TYPE_RECORD_AAAA) {
        return false;
    }
    for (const mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it->state == BROWSE_RUNNING && it->type == type && mdns_utils_str_case_equal(it->instance, hostname)) {
            return true;
        }
    }
    return false;
}

bool mdns_priv_browse_has_subtype(const char *service, const char *proto, const char *subtype)
{
    for (const mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it->state == BROWSE_RUNNING && (it->type == MDNS_BROWSE_TYPE_SERVICE || it->type == MDNS_BROWSE_TYPE_RECORD_PTR)
                && browse_matches_identity_with_subtype(it, service, proto, subtype)) {
            return true;
        }
    }
    return false;
}

/**
 * @brief  Remove and free the handler item from the browse item when `handler` is not NULL,
 *         otherwise remove and free the browse from browse linked list.
 *         Browse will be freed when no handlers exist.
 */
static void browse_finish(mdns_browse_t *browse, mdns_browse_handler_list_t *handler)
{
    if (!browse) {
        return;
    }

    for (mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it == browse) {
            if (handler) {
                queueDetach(mdns_browse_handler_list_t, it->handlers, handler);
                mdns_mem_free(handler);
            }

            if (!handler || !browse->handlers) {
                queueDetach(mdns_browse_t, s_browse, it);
                browse_item_free(it);
                mdns_priv_cache_trim_unsubscribed_records(esp_timer_get_time());
            }
            return;
        }
    }
}

/**
 * @brief  Allocate new browse structure
 */
static mdns_browse_t *browse_init(const char *instance, const char *service, const char *proto, const char *subtype,
                                  const mdns_browse_handler_list_t *handler_item, mdns_browse_type_t type)
{
    mdns_browse_t *browse = (mdns_browse_t *)mdns_mem_calloc(1, sizeof(mdns_browse_t));

    if (!browse) {
        HOOK_MALLOC_FAILED;
        return NULL;
    }

    browse->type = type;
    browse->state = BROWSE_INIT;
    if (!mdns_utils_str_null_or_empty(instance)) {
        browse->instance = mdns_mem_strndup(instance, MDNS_NAME_BUF_LEN - 1);
        if (!browse->instance) {
            HOOK_MALLOC_FAILED;
            browse_item_free(browse);
            return NULL;
        }
    }
    if (!mdns_utils_str_null_or_empty(service)) {
        browse->service = mdns_mem_strndup(service, MDNS_NAME_BUF_LEN - 1);
        if (!browse->service) {
            browse_item_free(browse);
            HOOK_MALLOC_FAILED;
            return NULL;
        }
    }
    if (!mdns_utils_str_null_or_empty(proto)) {
        browse->proto = mdns_mem_strndup(proto, MDNS_NAME_BUF_LEN - 1);
        if (!browse->proto) {
            browse_item_free(browse);
            return NULL;
        }
    }

    if (!mdns_utils_str_null_or_empty(subtype)) {
        browse->subtype = mdns_mem_strndup(subtype, MDNS_NAME_BUF_LEN - 1);
        if (!browse->subtype) {
            browse_item_free(browse);
            return NULL;
        }
    }

    browse->handlers = mdns_mem_calloc(1, sizeof(mdns_browse_handler_list_t));
    mdns_browse_handler_list_t *node = browse->handlers;
    if (!node) {
        HOOK_MALLOC_FAILED;
        browse_item_free(browse);
        return NULL;
    }
    node->handler = handler_item->handler;
    node->context = handler_item->context;
    node->state = BROWSE_INIT;

    return browse;
}

/**
 * @brief Send browse queries to all interfaces and protocols.
 */
static void browse_send_all(mdns_browse_t *browse)
{
    int64_t now_us = esp_timer_get_time();
    for (uint8_t interface_idx = 0; interface_idx < MDNS_MAX_INTERFACES; interface_idx++) {
        for (uint8_t protocol_idx = 0; protocol_idx < MDNS_IP_PROTOCOL_MAX; protocol_idx++) {
            browse_send_initial(browse, (mdns_if_t) interface_idx, (mdns_ip_protocol_t) protocol_idx, now_us);
        }
    }
}

/**
 * @brief  Set a new browse to running state and schedule retry query.
 */
static void browse_start(mdns_browse_t *browse, mdns_browse_handler_list_t *handler_item)
{
    if (!browse || browse->state == BROWSE_OFF || !handler_item || handler_item->state != BROWSE_INIT) {
        return;
    }
    const bool newly_running = (browse->state != BROWSE_RUNNING);
    browse->state = BROWSE_RUNNING;
    handler_item->state = BROWSE_RUNNING;

    if (newly_running) {
        mdns_priv_cache_reschedule_subscribed_records(esp_timer_get_time());
    }

    if (mdns_priv_cache_notify_browse(browse, handler_item) != ESP_OK) {
        ESP_LOGW(TAG, "Fails to notify browse on registration");
    }
    browse_send_all(browse);
}

void mdns_priv_browse_process_retry_due(int64_t now_us)
{
    if (s_next_retry_us == 0 || now_us < s_next_retry_us) {
        return;
    }
    s_next_retry_us = 0;

    for (mdns_browse_t *b = s_browse; b; b = b->next) {
        if (b->state != BROWSE_RUNNING) {
            continue;
        }

        for (uint8_t interface_idx = 0; interface_idx < MDNS_MAX_INTERFACES; interface_idx++) {
            for (uint8_t protocol_idx = 0; protocol_idx < MDNS_IP_PROTOCOL_MAX; protocol_idx++) {
                mdns_browse_retry_t *retry = &b->retry_items[interface_idx][protocol_idx];
                if (retry->rounds == 0) {
                    continue;
                }

                if (now_us >= retry->due_us) {
                    if (!browse_send(b, (mdns_if_t) interface_idx, (mdns_ip_protocol_t) protocol_idx) || --retry->rounds == 0) {
                        retry->rounds = 0;
                        retry->due_us = 0;
                        continue;
                    } else {
                        retry->due_us = now_us + MDNS_BROWSE_QUERY_MIN_INTERVAL_US;
                    }
                }
                update_retry_due(retry->due_us);
            }
        }
    }
}

mdns_browse_t *mdns_priv_browse_find_consumer(mdns_name_t *name, uint16_t type, mdns_if_t tcpip_if, mdns_ip_protocol_t ip_protocol)
{
    if (!s_browse) {
        return NULL;
    }
    // Only the address records need the netif
    const bool is_address = type == MDNS_TYPE_A || type == MDNS_TYPE_AAAA;
    const esp_netif_t *esp_netif = is_address ? mdns_priv_get_esp_netif(tcpip_if) : NULL;
    for (mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it->state != BROWSE_RUNNING) {
            continue;
        }
        // For browse, we only care about PTR, SRV, TXT, A and AAAA
        switch (type) {
        case MDNS_TYPE_PTR: {
            if (it->type != MDNS_BROWSE_TYPE_SERVICE && it->type != MDNS_BROWSE_TYPE_RECORD_PTR) {
                break;
            }
            bool subtype_matches = name->sub ? mdns_utils_str_case_equal(name->host, it->subtype) :
                                   mdns_utils_str_null_or_empty(it->subtype);
            if (mdns_utils_str_case_equal(name->service, it->service) && mdns_utils_str_case_equal(name->proto, it->proto)
                    && subtype_matches) {
                return it;
            }
            break;
        }
        case MDNS_TYPE_SRV:
        case MDNS_TYPE_TXT:
            if (it->type == MDNS_BROWSE_TYPE_SERVICE || it->type == MDNS_BROWSE_TYPE_RECORD_PTR) {
                if (mdns_utils_str_case_equal(name->service, it->service) && mdns_utils_str_case_equal(name->proto, it->proto)) {
                    return it;
                }
            } else if ((type == MDNS_TYPE_SRV && it->type == MDNS_BROWSE_TYPE_RECORD_SRV)
                       || (type == MDNS_TYPE_TXT && it->type == MDNS_BROWSE_TYPE_RECORD_TXT)) {
                if (mdns_utils_str_case_equal(name->host, it->instance) && mdns_utils_str_case_equal(name->service, it->service)
                        && mdns_utils_str_case_equal(name->proto, it->proto)) {
                    return it;
                }
            }
            break;
        case MDNS_TYPE_A:
        case MDNS_TYPE_AAAA:
            if (((it->type == MDNS_BROWSE_TYPE_RECORD_A && type == MDNS_TYPE_A)
                    || (it->type == MDNS_BROWSE_TYPE_RECORD_AAAA && type == MDNS_TYPE_AAAA))
                    && mdns_utils_str_case_equal(name->host, it->instance)) {
                return it;
            } else if (it->type == MDNS_BROWSE_TYPE_SERVICE &&
                       mdns_priv_cache_host_has_service(name->host, esp_netif, ip_protocol,
                                                        it->instance, it->service, it->proto)) {
                return it;
            }
            break;
        default:
            return NULL;
        }
    }
    return NULL;
}

void mdns_priv_browse_action(mdns_action_t *action, mdns_action_subtype_t type)
{
    if (type == ACTION_RUN) {
        switch (action->type) {
        case ACTION_BROWSE_START:
            browse_start(action->data.browse_add.browse, action->data.browse_add.handler_item);
            break;
        case ACTION_BROWSE_END:
            browse_finish(action->data.browse_add.browse, action->data.browse_add.handler_item);
            break;
        default:
            abort();
        }
        return;
    }
}

/**
 * @brief Match a running browse to service records, or a hostname-level address cache.
 *        @ref require_addr represents whether the caller requires a non-empty address list for A/AAAA record browses.
 */
static bool browse_matches_cache(const mdns_browse_t *browse, const mdns_cache_entry_t *entry,
                                 const mdns_service_cache_t *service, bool require_addr)
{
    if (!browse || browse->state != BROWSE_RUNNING || !browse->handlers) {
        return false;
    }

    switch (browse->type) {
    case MDNS_BROWSE_TYPE_SERVICE:
    case MDNS_BROWSE_TYPE_RECORD_PTR:
        return service && mdns_utils_str_case_equal(browse->service, service->service)
               && mdns_utils_str_case_equal(browse->proto, service->proto);
    case MDNS_BROWSE_TYPE_RECORD_SRV:
        return service && service->srv_present
               && mdns_utils_str_case_equal(browse->service, service->service)
               && mdns_utils_str_case_equal(browse->proto, service->proto)
               && mdns_utils_str_case_equal(browse->instance, service->instance_name);
    case MDNS_BROWSE_TYPE_RECORD_TXT:
        return service && service->txt_present
               && mdns_utils_str_case_equal(browse->service, service->service)
               && mdns_utils_str_case_equal(browse->proto, service->proto)
               && mdns_utils_str_case_equal(browse->instance, service->instance_name);
    case MDNS_BROWSE_TYPE_RECORD_A:
    case MDNS_BROWSE_TYPE_RECORD_AAAA:
        if (service || !entry || !mdns_utils_str_case_equal(browse->instance, entry->hostname)) {
            return false;
        }
        if (!require_addr) {
            return true;
        }
        for (const mdns_cache_addr_t *addr = entry->addr_list; addr; addr = addr->next) {
            if ((browse->type == MDNS_BROWSE_TYPE_RECORD_A && addr->addr.type == ESP_IPADDR_TYPE_V4)
                    || (browse->type == MDNS_BROWSE_TYPE_RECORD_AAAA && addr->addr.type == ESP_IPADDR_TYPE_V6)) {
                return true;
            }
        }
        return false;
    default:
        return false;
    }
}

/**
 * @brief Check if a running browse matches a service cache with service name, proto, and possible subtype.
 *        If subtype node is found in cache and `out_subtype` is valid, the subtype node in cache will be passed to it.
 */
static bool browse_matches_cache_with_subtype(const mdns_browse_t *browse, const mdns_cache_entry_t *entry,
                                              const mdns_service_cache_t *service, const mdns_cache_subtype_t **out_subtype,
                                              bool require_addr)
{
    const mdns_cache_subtype_t* subtype_node = NULL;
    if (out_subtype) {
        *out_subtype = NULL;
    }

    if (!browse_matches_cache(browse, entry, service, require_addr)) {
        return false;
    }
    if (browse->type != MDNS_BROWSE_TYPE_SERVICE && browse->type != MDNS_BROWSE_TYPE_RECORD_PTR) {
        return true;
    }

    if (mdns_utils_str_null_or_empty(browse->subtype)) {
        return service->ptr_present;
    }

    subtype_node = mdns_priv_cache_service_find_subtype(service, browse->subtype);
    if (out_subtype) {
        *out_subtype = subtype_node;
    }
    return subtype_node != NULL;
}

/**
 * @brief Build and sync a temporary result for a browse from cache.
 *
 * @note Notify the specific callback when `notifier` is not NULL, otherwise notify all running callbacks under `browse`
 */
static esp_err_t browse_build_and_notify_temp_result(mdns_browse_t *browse, const mdns_cache_entry_t *entry,
                                                     const mdns_service_cache_t *service, const mdns_cache_subtype_t *subtype,
                                                     mdns_cache_record_mask_t removed_records, const mdns_browse_handler_list_t *handler)
{
    mdns_result_t *result = NULL;
    esp_err_t ret = mdns_priv_cache_to_result(entry, service, subtype, get_browse_projection_record_mask(browse),
                                              removed_records, &result);
    if (ret != ESP_OK) {
        return ret;
    }

    DBG_BROWSE_RESULTS(result, browse);

    for (const mdns_browse_handler_list_t *it = handler ? handler : browse->handlers; it; it = handler ? NULL : it->next) {
        if (browse->state != BROWSE_RUNNING) {
            break;
        }
        if (it->state != BROWSE_RUNNING) {
            continue;
        }
        mdns_priv_service_unlock();
        it->handler(result, it->context);
        mdns_priv_service_lock();
    }

    mdns_priv_query_results_free(result);
    return ESP_OK;
}

static bool browse_need_update(const mdns_browse_t *browse, const mdns_cache_subtype_t *subtype,
                               mdns_cache_record_mask_t records)
{
    if (!browse) {
        return false;
    }

    bool has_subtype = !mdns_utils_str_null_or_empty(browse->subtype);
    bool ptr_need_update = has_subtype ? (records & MDNS_CACHE_RECORD_SUBTYPE) && subtype && subtype->pending_sync
                           : (records & MDNS_CACHE_RECORD_PTR);

    switch (browse->type) {
    case MDNS_BROWSE_TYPE_SERVICE:
        return (records & MDNS_CACHE_RECORD_BROWSE_SHARED) || ptr_need_update;
    case MDNS_BROWSE_TYPE_RECORD_PTR:
        return ptr_need_update;
    case MDNS_BROWSE_TYPE_RECORD_SRV:
        return (records & MDNS_CACHE_RECORD_SRV) != 0;
    case MDNS_BROWSE_TYPE_RECORD_TXT:
        return (records & MDNS_CACHE_RECORD_TXT) != 0;
    case MDNS_BROWSE_TYPE_RECORD_A:
    case MDNS_BROWSE_TYPE_RECORD_AAAA:
        return (records & get_browse_record_mask(browse)) != 0;
    default:
        return false;
    }
}

bool mdns_priv_browse_update_from_cache(const mdns_cache_entry_t *entry, const mdns_service_cache_t *service,
                                        mdns_cache_record_mask_t records)
{
    if (!entry) {
        return false;
    }

    bool updated = true;

    for (mdns_browse_t *browse = s_browse; browse; browse = browse->next) {
        const mdns_cache_subtype_t *subtype = NULL;
        if (!browse_matches_cache_with_subtype(browse, entry, service, &subtype, false)) {
            continue;
        }
        if (!browse_need_update(browse, subtype, records)) {
            continue;
        }
        updated &= (browse_build_and_notify_temp_result(browse, entry, service, subtype, MDNS_CACHE_RECORD_INVALID, NULL) == ESP_OK);
    }

    return updated;
}

esp_err_t mdns_priv_browse_notify_from_cache(const mdns_cache_entry_t *entry, const mdns_service_cache_t *service,
                                             mdns_browse_t *browse, const mdns_browse_handler_list_t *handler)
{
    const mdns_cache_subtype_t *subtype = NULL;

    if (!entry || !browse || !handler) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!browse_matches_cache_with_subtype(browse, entry, service, &subtype, true)) {
        return ESP_ERR_NOT_FOUND;
    }

    return browse_build_and_notify_temp_result(browse, entry, service, subtype, MDNS_CACHE_RECORD_INVALID, handler);
}

bool mdns_priv_browse_notify_record_removed_from_cache(const mdns_cache_entry_t *entry, const mdns_service_cache_t *service,
                                                       const mdns_cache_subtype_t *subtype, mdns_cache_record_type_t removed_record)
{
    if (!entry) {
        return false;
    }

    bool notified = true;

    for (mdns_browse_t *browse = s_browse; browse; browse = browse->next) {
        mdns_cache_record_mask_t browse_record_mask = get_browse_record_mask(browse);
        if (!(browse_record_mask & removed_record)) {
            continue;
        }
        if (!browse_matches_cache(browse, entry, service, true)) {
            continue;
        }
        if (subtype && !mdns_utils_str_case_equal(subtype->subtype, browse->subtype)) {
            continue;
        }
        notified &= (browse_build_and_notify_temp_result(browse, entry, service, subtype, browse_record_mask, NULL) == ESP_OK);
    }

    return notified;
}

static mdns_browse_t *browse_new(const char *instance, const char *service, const char *proto, const char *subtype,
                                 const mdns_browse_handler_list_t *handler, mdns_browse_type_t type)
{
    mdns_browse_t *browse = NULL;
    mdns_browse_handler_list_t *new_handler = NULL;
    bool browse_exists = false;

    if (browse_args_valid(instance, service, proto, subtype, type) != ESP_OK) {
        return NULL;
    }
    if (!handler || !handler->handler || (handler->handler == mdns_browse_legacy_handler && !handler->context)) {
        return NULL;
    }

    browse = browse_init(instance, service, proto, subtype, handler, type);
    if (!browse) {
        return NULL;
    }
    new_handler = browse->handlers;

    mdns_priv_service_lock();
    // Check if the browse already exists before sending action
    for (mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it->state != BROWSE_OFF && browse_match(it, browse->instance, browse->service, browse->proto,
                                                    browse->subtype, browse->type)) {
            for (mdns_browse_handler_list_t *node = it->handlers; node; node = node->next) {
                if (node->state != BROWSE_OFF && browse_notifier_matches(node, new_handler)) {
                    if (type == MDNS_BROWSE_TYPE_RECORD_A || type == MDNS_BROWSE_TYPE_RECORD_AAAA) {
                        ESP_LOGW(TAG, "Address browse already exists: %s", browse->instance);
                    } else {
                        bool has_subtype = !mdns_utils_str_null_or_empty(subtype);
                        bool has_instance = it->type == MDNS_BROWSE_TYPE_RECORD_SRV || it->type == MDNS_BROWSE_TYPE_RECORD_TXT;
                        ESP_LOGW(TAG, "Browse already exists: %s%s%s%s%s.%s", has_subtype ? subtype : "",
                                 has_subtype ? "._sub." : "", has_instance ? browse->instance : "",
                                 has_instance ? "." : "", browse->service, browse->proto);
                    }
                    goto error;
                }
            }
            browse_exists = true;
            // `browse->notifiers` will be reused, other components are freed.
            browse->handlers = NULL;
            browse_item_free(browse);
            browse = it;
        }
    }

    if (send_browse_action(ACTION_BROWSE_START, browse, new_handler) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to send browse start action");
        goto error;
    }

    if (!browse_exists) {
        browse->next = s_browse;
        s_browse = browse;
    } else {
        // Reuse the `mdns_browse_notifier_t` created by `browse_init()`
        new_handler->next = browse->handlers;
        browse->handlers = new_handler;
    }
    mdns_priv_service_unlock();
    return browse;

error:
    if (!browse_exists) {
        browse_item_free(browse);
    } else {
        mdns_mem_free(new_handler);
    }
    mdns_priv_service_unlock();
    return NULL;
}

static esp_err_t browse_delete(const char *instance, const char *service, const char *proto,
                               const char *subtype, mdns_browse_type_t type)
{
    mdns_browse_t *browse = NULL;
    esp_err_t ret = browse_args_valid(instance, service, proto, subtype, type);
    if (ret != ESP_OK) {
        return ESP_FAIL;
    }

    mdns_priv_service_lock();
    for (mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it->state != BROWSE_OFF && browse_match(it, instance, service, proto, subtype, type)) {
            browse = it;
            break;
        }
    }
    if (!browse) {
        mdns_priv_service_unlock();
        return ESP_FAIL;
    }

    mdns_browse_state_t prev_state = browse->state;
    browse->state = BROWSE_OFF;

    if (send_browse_action(ACTION_BROWSE_END, browse, NULL) != ESP_OK) {
        browse->state = prev_state;
        mdns_priv_service_unlock();
        return ESP_ERR_NO_MEM;
    }

    mdns_priv_service_unlock();
    return ESP_OK;
}

static esp_err_t browse_delete_notifier(const char *instance, const char *service, const char *proto, const char *subtype,
                                        mdns_browse_type_t type, const mdns_browse_handler_list_t *handler)
{
    esp_err_t ret = browse_args_valid(instance, service, proto, subtype, type);
    if (ret != ESP_OK) {
        return ret;
    }
    if (!handler || !handler->handler || (handler->handler == mdns_browse_legacy_handler && !handler->context)) {
        return ESP_ERR_INVALID_ARG;
    }

    mdns_priv_service_lock();
    for (mdns_browse_t *it = s_browse; it; it = it->next) {
        if (it->state == BROWSE_OFF || !browse_match(it, instance, service, proto, subtype, type)) {
            continue;
        }

        bool has_registered = false;
        mdns_browse_handler_list_t *handler_in_list = NULL;

        for (mdns_browse_handler_list_t *node = it->handlers; node; node = node->next) {
            if (node->state != BROWSE_OFF && browse_notifier_matches(node, handler)) {
                handler_in_list = node;
            } else {
                has_registered |= (node->state != BROWSE_OFF);
            }
        }
        if (!handler_in_list) {
            break;
        }

        mdns_browse_state_t prev_state = it->state;
        mdns_browse_state_t prev_notifier_state = handler_in_list->state;

        handler_in_list->state = BROWSE_OFF;
        // Stop the browse when no registered callbacks remain
        if (!has_registered) {
            it->state = BROWSE_OFF;
        }
        ret = send_browse_action(ACTION_BROWSE_END, it, handler_in_list);
        if (ret != ESP_OK) {
            it->state = prev_state;
            handler_in_list->state = prev_notifier_state;
        }
        mdns_priv_service_unlock();
        return ret;
    }
    mdns_priv_service_unlock();
    return ESP_ERR_NOT_FOUND;
}

/**
 * @defgroup MDNS_PUBLIC_API
 */
mdns_browse_t *mdns_browse_new(const char *service, const char *proto, mdns_browse_notify_t notifier)
{
    return mdns_browse_new_with_subtype(service, proto, NULL, notifier);
}

mdns_browse_t *mdns_browse_new_with_context(const char *service, const char *proto, mdns_browse_handler_t handler,
                                            void *context)
{
    return mdns_browse_new_with_subtype_with_context(service, proto, NULL, handler, context);
}

mdns_browse_t *mdns_browse_new_with_subtype(const char *service, const char *proto, const char *subtype, mdns_browse_notify_t notifier)
{
    const mdns_browse_handler_list_t spec = {
        .handler = mdns_browse_legacy_handler,
        .context = (void *)notifier,
    };
    return browse_new(NULL, service, proto, subtype, &spec, MDNS_BROWSE_TYPE_SERVICE);
}

mdns_browse_t *mdns_browse_new_with_subtype_with_context(const char *service, const char *proto, const char *subtype,
                                                         mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_new(NULL, service, proto, subtype, &spec, MDNS_BROWSE_TYPE_SERVICE);
}

esp_err_t mdns_browse_delete(const char *service, const char *proto)
{
    return mdns_browse_delete_with_subtype(service, proto, NULL);
}

esp_err_t mdns_browse_delete_with_subtype(const char *service, const char *proto, const char *subtype)
{
    return browse_delete(NULL, service, proto, subtype, MDNS_BROWSE_TYPE_SERVICE);
}

esp_err_t mdns_browse_delete_notify(const char *service, const char *proto, const char *subtype,
                                    mdns_browse_notify_t notifier)
{
    const mdns_browse_handler_list_t spec = {
        .handler = mdns_browse_legacy_handler,
        .context = (void *)notifier,
    };
    return browse_delete_notifier(NULL, service, proto, subtype, MDNS_BROWSE_TYPE_SERVICE, &spec);
}

esp_err_t mdns_browse_delete_handler(const char *service, const char *proto, const char *subtype,
                                     mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_delete_notifier(NULL, service, proto, subtype, MDNS_BROWSE_TYPE_SERVICE, &spec);
}

mdns_browse_t *mdns_browse_record_ptr_new(const char *service, const char *proto, const char *subtype,
                                          mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_new(NULL, service, proto, subtype, &spec, MDNS_BROWSE_TYPE_RECORD_PTR);
}

esp_err_t mdns_browse_record_ptr_delete(const char *service, const char *proto, const char *subtype)
{
    return browse_delete(NULL, service, proto, subtype, MDNS_BROWSE_TYPE_RECORD_PTR);
}

esp_err_t mdns_browse_record_ptr_delete_handler(const char *service, const char *proto, const char *subtype,
                                                mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_delete_notifier(NULL, service, proto, subtype, MDNS_BROWSE_TYPE_RECORD_PTR, &spec);
}

mdns_browse_t *mdns_browse_record_srv_new(const char *instance, const char *service, const char *proto,
                                          mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_new(instance, service, proto, NULL, &spec, MDNS_BROWSE_TYPE_RECORD_SRV);
}

esp_err_t mdns_browse_record_srv_delete(const char *instance, const char *service, const char *proto)
{
    return browse_delete(instance, service, proto, NULL, MDNS_BROWSE_TYPE_RECORD_SRV);
}

esp_err_t mdns_browse_record_srv_delete_handler(const char *instance, const char *service, const char *proto,
                                                mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_delete_notifier(instance, service, proto, NULL, MDNS_BROWSE_TYPE_RECORD_SRV, &spec);
}

mdns_browse_t *mdns_browse_record_txt_new(const char *instance, const char *service, const char *proto,
                                          mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_new(instance, service, proto, NULL, &spec, MDNS_BROWSE_TYPE_RECORD_TXT);
}

esp_err_t mdns_browse_record_txt_delete(const char *instance, const char *service, const char *proto)
{
    return browse_delete(instance, service, proto, NULL, MDNS_BROWSE_TYPE_RECORD_TXT);
}

esp_err_t mdns_browse_record_txt_delete_handler(const char *instance, const char *service, const char *proto,
                                                mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_delete_notifier(instance, service, proto, NULL, MDNS_BROWSE_TYPE_RECORD_TXT, &spec);
}

#ifdef CONFIG_LWIP_IPV4
mdns_browse_t *mdns_browse_record_a_new(const char *hostname, mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_new(hostname, NULL, NULL, NULL, &spec, MDNS_BROWSE_TYPE_RECORD_A);
}

esp_err_t mdns_browse_record_a_delete(const char *hostname)
{
    return browse_delete(hostname, NULL, NULL, NULL, MDNS_BROWSE_TYPE_RECORD_A);
}

esp_err_t mdns_browse_record_a_delete_handler(const char *hostname,
                                              mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_delete_notifier(hostname, NULL, NULL, NULL, MDNS_BROWSE_TYPE_RECORD_A, &spec);
}
#endif

#ifdef CONFIG_LWIP_IPV6
mdns_browse_t *mdns_browse_record_aaaa_new(const char *hostname, mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_new(hostname, NULL, NULL, NULL, &spec, MDNS_BROWSE_TYPE_RECORD_AAAA);
}

esp_err_t mdns_browse_record_aaaa_delete(const char *hostname)
{
    return browse_delete(hostname, NULL, NULL, NULL, MDNS_BROWSE_TYPE_RECORD_AAAA);
}

esp_err_t mdns_browse_record_aaaa_delete_handler(const char *hostname,
                                                 mdns_browse_handler_t handler, void *context)
{
    const mdns_browse_handler_list_t spec = {
        .handler = handler,
        .context = context,
    };
    return browse_delete_notifier(hostname, NULL, NULL, NULL, MDNS_BROWSE_TYPE_RECORD_AAAA, &spec);
}
#endif
