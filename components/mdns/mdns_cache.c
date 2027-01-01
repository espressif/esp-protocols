/*
 * SPDX-FileCopyrightText: 2026-2027 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include "esp_check.h"
#include "esp_log.h"
#include "esp_random.h"
#include "mdns_browser.h"
#include "mdns_cache.h"
#include "mdns_mem_caps.h"
#include "mdns_netif.h"
#include "mdns_pcb.h"
#include "mdns_querier.h"
#include "mdns_utils.h"

#define MDNS_CACHE_UNSUBSCRIBED_GRACE_SEC 300 // Maximum lifetime of cache records without consumers
#define MDNS_CACHE_REQUERY_TTL_JITTER_PERCENTAGE 2
#define MDNS_CACHE_REQUERY_MIN_TTL_PERCENTAGE 80
#define MDNS_CACHE_REQUERY_TTL_STEP_PERCENTAGE 5
#define MDNS_CACHE_REQUERY_MIN_INTERVAL_US (1LL * MDNS_US_PER_SEC)
#define MDNS_CACHE_MAX_TTL_SEC MDNS_ANSWER_PTR_TTL // RFC 6762 §10 recommended TTL for shared records
#define MDNS_CACHE_RESOLVE_MIN_INTERVAL_SEC 1
#define MDNS_CACHE_RESOLVE_MAX_INTERVAL_SEC 3600 // RFC 6762 §5.2 maximum interval of continuous queries

static const char *TAG = "mdns_cache";

static mdns_cache_entry_t *s_cache;
static mdns_cache_expiry_t *s_expiry;
static bool s_sync_pending;
static int64_t s_next_resolve_us;

static bool cache_record_has_consumer(const mdns_cache_expiry_t *node);

static uint32_t cache_clamp_ttl(uint32_t ttl)
{
    return ttl > MDNS_CACHE_MAX_TTL_SEC ? MDNS_CACHE_MAX_TTL_SEC : ttl;
}

static bool cache_records_at_limit(void)
{
    size_t n = 0;

    for (mdns_cache_expiry_t *it = s_expiry; it; it = it->next) {
        if (++n >= CONFIG_MDNS_CACHE_MAX_RECORDS) {
            return true;
        }
    }
    return false;
}

static uint32_t expiry_get_ttl(const mdns_cache_expiry_t *node)
{
    if (!node) {
        return 0;
    }
    switch (node->record_mask) {
    case MDNS_CACHE_RECORD_PTR:
        return node->service ? node->service->ptr_ttl : 0;
    case MDNS_CACHE_RECORD_SUBTYPE:
        return node->subtype ? node->subtype->ttl : 0;
    case MDNS_CACHE_RECORD_SRV:
        return node->service ? node->service->srv_ttl : 0;
    case MDNS_CACHE_RECORD_TXT:
        return node->service ? node->service->txt_ttl : 0;
    case MDNS_CACHE_RECORD_ADDR:
        return node->addr ? node->addr->ttl : 0;
    default:
        return 0;
    }
}

/**
 * @brief Insert expiry node `node` into the linked list `*head` by `next_action_us`
 */
static void expiry_insert_into_sorted_list(mdns_cache_expiry_t **head, mdns_cache_expiry_t *node)
{
    mdns_cache_expiry_t **link = head;
    while (*link && (*link)->next_action_us <= node->next_action_us) {
        link = &(*link)->next;
    }
    node->next = *link;
    *link = node;
}

/**
 * @brief Merge a sorted expiry node list into `s_expiry`
 */
static void expiry_merge_sorted_list(mdns_cache_expiry_t *head)
{
    mdns_cache_expiry_t **link = &s_expiry;
    mdns_cache_expiry_t *it = head;

    while (it && *link) {
        if (it->next_action_us < (*link)->next_action_us) {
            mdns_cache_expiry_t *it_next = it->next;
            it->next = *link;
            *link = it;
            link = &it->next;
            it = it_next;
        } else {
            link = &(*link)->next;
        }
    }
    if (it) {
        *link = it;
    }
}

/**
 * @brief Plan the next action for expiry node, start from `first_stage` to find the minimum stage for next action.
 *        Only called on valid cache update (`expiry_schedule()`),
 *        or cache natural expiring process (`mdns_priv_cache_refresh_records()`).
 */
static void expiry_plan_next_action(mdns_cache_expiry_t *node, mdns_cache_refresh_stage_t first_stage, int64_t now_us)
{
    uint32_t ttl = expiry_get_ttl(node);
    const int64_t expire_at_us = node->last_updated_at_us + (int64_t)ttl * MDNS_US_PER_SEC;
    const int64_t earliest_query_us = now_us + MDNS_CACHE_REQUERY_MIN_INTERVAL_US;
    // natural expiration of a cache node with consumer
    if (first_stage == MDNS_CACHE_REFRESH_EXPIRE || earliest_query_us >= expire_at_us) {
        node->refresh_state = MDNS_CACHE_REFRESH_EXPIRE;
        node->next_action_us = expire_at_us;
        return;
    }

    // jitter range is [0, 2% * TTL]
    const uint64_t jitter_range_us = (uint64_t)ttl * (MDNS_US_PER_SEC / MDNS_PERCENTAGE) * MDNS_CACHE_REQUERY_TTL_JITTER_PERCENTAGE;
    const uint64_t rand_val = ((uint64_t)esp_random() << 32) | (uint64_t)esp_random();
    const int64_t jitter_us = (int64_t)(rand_val % jitter_range_us);

    const int64_t min_elapsed_us = (int64_t)ttl * (MDNS_US_PER_SEC / MDNS_PERCENTAGE) * MDNS_CACHE_REQUERY_MIN_TTL_PERCENTAGE;
    const int64_t base_action_us = node->last_updated_at_us + min_elapsed_us + jitter_us;
    const int64_t step_us = (int64_t)ttl * (MDNS_US_PER_SEC / MDNS_PERCENTAGE) * MDNS_CACHE_REQUERY_TTL_STEP_PERCENTAGE;

    // Enter the minimum stage that earliest_query_us <= action_us < expire_at_us, or enter MDNS_CACHE_REFRESH_EXPIRE if not satisfied.
    int64_t steps = (int64_t)first_stage;
    const int64_t expected_action_us = base_action_us + steps * step_us;
    if (earliest_query_us > expected_action_us) {
        const int64_t delta_us = earliest_query_us - expected_action_us;
        const int64_t extra_steps = (delta_us / step_us) + ((delta_us % step_us) != 0 ? 1 : 0);
        steps += extra_steps;
    }
    if (steps >= MDNS_CACHE_REFRESH_EXPIRE) {
        node->refresh_state = MDNS_CACHE_REFRESH_EXPIRE;
        node->next_action_us = expire_at_us;
        return;
    }

    node->refresh_state = (mdns_cache_refresh_state_t)steps;
    node->next_action_us = base_action_us + steps * step_us;
}

/**
 * @brief Insert a new expiry node to the head of `s_expiry` list.
 *
 * @note Should call `expiry_schedule` after this function to schedule the node to the correct position in the list.
 */
static bool expiry_new(mdns_cache_record_type_t type, mdns_cache_entry_t *entry,
                       mdns_service_cache_t *service, mdns_cache_addr_t *addr, mdns_cache_subtype_t *subtype)
{
    if (cache_records_at_limit()) {
        return false;
    }

    mdns_cache_expiry_t *node = mdns_mem_calloc(1, sizeof(mdns_cache_expiry_t));
    if (!node) {
        HOOK_MALLOC_FAILED;
        return false;
    }

    node->entry = entry;
    node->service = service;
    node->addr = addr;
    node->subtype = subtype;
    node->record_mask = (mdns_cache_record_mask_t)type;
    node->refresh_state = MDNS_CACHE_REFRESH_80_PERCENT;
    node->queued = false;
    node->last_updated_at_us = INT64_MAX;
    node->next_action_us = INT64_MAX;
    node->next = s_expiry;
    s_expiry = node;
    return true;
}

/**
 * @brief schedule expiry node on receiving response
 */
static void expiry_schedule(mdns_cache_record_mask_t record_mask, mdns_cache_entry_t *entry,
                            mdns_service_cache_t *service, mdns_cache_addr_t *addr, mdns_cache_subtype_t *subtype)
{
    if (!entry || (record_mask == MDNS_CACHE_RECORD_ADDR ? !addr : !service)
            || (record_mask == MDNS_CACHE_RECORD_SUBTYPE && !subtype)) {
        return;
    }

    mdns_cache_expiry_t **link = &s_expiry;
    mdns_cache_expiry_t *node = NULL;

    while (*link) {
        mdns_cache_expiry_t *it = *link;
        if (it->record_mask == record_mask && it->entry == entry
                && (record_mask == MDNS_CACHE_RECORD_ADDR ? it->addr == addr : it->service == service)
                && (record_mask != MDNS_CACHE_RECORD_SUBTYPE || it->subtype == subtype)) {
            node = it;
            *link = it->next;
            break;
        }
        link = &it->next;
    }

    if (!node) {
        ESP_LOGE(TAG, "Cannot find expiry node for cache record");
        return;
    }

    const uint32_t ttl = expiry_get_ttl(node);
    const int64_t prev_action_us = node->next_action_us;
    if (ttl == 0) {
        node->refresh_state = MDNS_CACHE_REFRESH_EXPIRE;
        node->last_updated_at_us = 0;
        node->next_action_us = 0;
    } else {
        const int64_t now_us = esp_timer_get_time();
        node->last_updated_at_us = now_us;
        const mdns_cache_refresh_stage_t initial_stage = cache_record_has_consumer(node)
                                                         ? MDNS_CACHE_REFRESH_80_PERCENT
                                                         : MDNS_CACHE_REFRESH_EXPIRE;
        expiry_plan_next_action(node, initial_stage, now_us);
    }

    // If next action time is extended, we can start the traverse from current node; otherwise start from the beginning.
    const bool extended = node->next_action_us > prev_action_us && node->queued;
    if (!extended) {
        link = &s_expiry;
    }

    while (*link && (*link)->next_action_us < node->next_action_us) {
        link = &(*link)->next;
    }
    node->next = *link;
    *link = node;
    node->queued = true;
}

void mdns_priv_cache_append_known_ptrs(mdns_tx_packet_t *packet, const mdns_search_once_t *search, int64_t now_us)
{
    if (!packet || !search || search->type != MDNS_TYPE_PTR || !s_expiry ||
            !mdns_utils_str_null_or_empty(search->instance) || mdns_utils_str_null_or_empty(search->service) ||
            mdns_utils_str_null_or_empty(search->proto)) {
        return;
    }
    const esp_netif_t *netif = mdns_priv_get_esp_netif(packet->tcpip_if);
    if (!netif) {
        return;
    }

    const bool has_subtype = !mdns_utils_str_null_or_empty(search->subtype);
    const mdns_cache_record_type_t type = has_subtype ? MDNS_CACHE_RECORD_SUBTYPE : MDNS_CACHE_RECORD_PTR;
    mdns_out_answer_t **tail = &packet->known_answers;
    while (*tail) {
        tail = &(*tail)->next;
    }
    for (const mdns_cache_expiry_t *node = s_expiry; node; node = node->next) {
        const int64_t expires_at_us = node->last_updated_at_us + (int64_t)expiry_get_ttl(node) * MDNS_US_PER_SEC;
        if (node->record_mask != type || !node->queued || expires_at_us <= now_us ||
                node->entry->esp_netif != netif || node->entry->ip_protocol != packet->ip_protocol) {
            continue;
        }
        const mdns_service_cache_t *service = node->service;
        if (!mdns_utils_str_case_equal(service->service, search->service) || !mdns_utils_str_case_equal(service->proto, search->proto) ||
                (has_subtype ? !mdns_utils_str_case_equal(node->subtype->subtype, search->subtype) : !service->ptr_present)) {
            continue;
        }
        const uint32_t original_ttl = has_subtype ? node->subtype->ttl : service->ptr_ttl;
        const int64_t remaining = (expires_at_us - now_us) / MDNS_US_PER_SEC;
        if (!original_ttl || remaining * 2 < original_ttl) {
            continue;
        }

        mdns_out_answer_t *answer = mdns_mem_calloc(1, sizeof(*answer));
        if (!answer) {
            HOOK_MALLOC_FAILED;
            return;
        }
        answer->type = MDNS_TYPE_PTR;
        answer->custom_instance = service->instance_name;
        answer->custom_service = service->service;
        answer->custom_proto = service->proto;
        answer->custom_subtype = has_subtype ? node->subtype->subtype : NULL;
        answer->known_ttl = (uint32_t)remaining;
        *tail = answer;
        tail = &answer->next;
    }
}

static bool update_ttl(uint32_t *cached_ttl, uint32_t ttl)
{
    if (*cached_ttl == ttl) {
        return false;
    }
    *cached_ttl = ttl;
    return true;
}

static bool service_match(const mdns_service_cache_t *cache, const char *instance, const char *service, const char *proto)
{
    return mdns_utils_str_case_equal(cache->instance_name, instance) && mdns_utils_str_case_equal(cache->service, service)
           && mdns_utils_str_case_equal(cache->proto, proto);
}

static bool addr_equal(const esp_ip_addr_t *a, const esp_ip_addr_t *b)
{
    if (a->type != b->type) {
        return false;
    }

#ifdef CONFIG_LWIP_IPV6
    if (a->type == ESP_IPADDR_TYPE_V6) {
        return !memcmp(a->u_addr.ip6.addr, b->u_addr.ip6.addr, sizeof(a->u_addr.ip6.addr));
    }
#endif
#ifdef CONFIG_LWIP_IPV4
    if (a->type == ESP_IPADDR_TYPE_V4) {
        return a->u_addr.ip4.addr == b->u_addr.ip4.addr;
    }
#endif

    return false;
}

/**
 * @note Ensure service is not NULL before calling this function.
 */
static bool service_cache_is_empty(const mdns_service_cache_t *service)
{
    return service && (!service->ptr_present && !service->srv_present && !service->txt_present && !service->subtype_list);
}

/**
 * @brief Mark sync out flags for a service cache.
 *
 * @param service_entry Service cache entry to mark sync out flags for.
 * @param result Result of the update operation.
 * @param records Record types to mark for notification.
 */
static void service_cache_mark_sync_out(mdns_service_cache_t *service_entry, mdns_cache_update_result_t result,
                                        mdns_cache_record_mask_t records)
{
    if (service_entry && (result == MDNS_CACHE_ADDED || result == MDNS_CACHE_UPDATED)) {
        service_entry->sync_records |= records;
        s_sync_pending = true;
    }
}

/**
 * @brief Clear sync out flags for a service cache.
 *
 * @param service_entry Service cache entry to clear sync out flags for.
 */
static void service_cache_clear_sync_out(mdns_service_cache_t *service_entry)
{
    if (!service_entry) {
        return;
    }

    service_entry->sync_records = 0;

    for (mdns_cache_subtype_t *it = service_entry->subtype_list; it; it = it->next) {
        it->pending_sync = false;
    }
}

/**
 * @brief Find a cache entry by hostname, esp_netif, and ip_protocol.
 *
 * @param hostname      The hostname to find.
 * @param esp_netif     Pointer to the esp_netif to find.
 * @param ip_protocol   IP protocol to find.
 *
 * @return Pointer to the cache entry if found, NULL otherwise.
 */
static mdns_cache_entry_t *cache_find_entry(const char *hostname, const esp_netif_t *esp_netif,
                                            mdns_ip_protocol_t ip_protocol)
{
    mdns_cache_entry_t *entry = s_cache;
    while (entry) {
        if (mdns_utils_str_case_equal_nullable(entry->hostname, hostname) && entry->esp_netif == esp_netif
                && entry->ip_protocol == ip_protocol) {
            return entry;
        }
        entry = entry->next;
    }
    return NULL;
}

/**
 * @brief Find a service cache entry by esp_netif, ip_protocol, instance, service, and proto.
 *
 * @param esp_netif     Pointer to the esp_netif to find.
 * @param ip_protocol   IP protocol to find.
 * @param instance      The instance name to find.
 * @param service       The service name to find.
 * @param proto         The protocol to find.
 * @param owner_entry   Receives the pointer to the cache entry that owns the service cache.
 *
 * @return Pointer to the service cache entry if found, NULL otherwise.
 */
static mdns_service_cache_t *cache_find_service(const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                                const char *instance, const char *service, const char *proto,
                                                mdns_cache_entry_t **owner_entry)
{
    mdns_cache_entry_t *entry = s_cache;
    if (owner_entry) {
        *owner_entry = NULL;
    }

    while (entry) {
        if (entry->esp_netif == esp_netif && entry->ip_protocol == ip_protocol) {
            mdns_service_cache_t *service_entry = entry->service_cache_list;
            while (service_entry) {
                if (service_match(service_entry, instance, service, proto)) {
                    if (owner_entry) {
                        *owner_entry = entry;
                    }
                    return service_entry;
                }
                service_entry = service_entry->next;
            }
        }
        entry = entry->next;
    }
    return NULL;
}

bool mdns_priv_cache_host_has_service(const char *hostname, const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                      const char *instance, const char *service, const char *proto)
{
    mdns_cache_entry_t *entry = cache_find_entry(hostname, esp_netif, ip_protocol);
    if (!entry) {
        return false;
    }

    for (const mdns_service_cache_t *it = entry->service_cache_list; it; it = it->next) {
        if (mdns_utils_str_case_equal(it->service, service) && mdns_utils_str_case_equal(it->proto, proto)
                && (mdns_utils_str_null_or_empty(instance) || mdns_utils_str_case_equal(it->instance_name, instance))) {
            return true;
        }
    }

    return false;
}

static void service_entry_free(mdns_service_cache_t *service_entry)
{
    mdns_mem_free(service_entry->instance_name);
    mdns_mem_free(service_entry->service);
    mdns_mem_free(service_entry->proto);
    while (service_entry->subtype_list) {
        mdns_cache_subtype_t *subtype = service_entry->subtype_list;
        service_entry->subtype_list = subtype->next;
        mdns_mem_free(subtype->subtype);
        mdns_mem_free(subtype);
    }
    while (service_entry->txt_list) {
        mdns_txt_linked_item_t *txt = service_entry->txt_list;
        service_entry->txt_list = service_entry->txt_list->next;
        mdns_mem_free((char *)txt->key);
        mdns_mem_free(txt->value);
        mdns_mem_free(txt);
    }
    mdns_mem_free(service_entry);
}

static void cache_entry_free(mdns_cache_entry_t *entry)
{
    mdns_mem_free(entry->hostname);
    while (entry->addr_list) {
        mdns_cache_addr_t *addr = entry->addr_list;
        entry->addr_list = entry->addr_list->next;
        mdns_mem_free(addr);
    }
    while (entry->service_cache_list) {
        mdns_service_cache_t *service_entry = entry->service_cache_list;
        entry->service_cache_list = entry->service_cache_list->next;
        service_entry_free(service_entry);
    }
    mdns_mem_free(entry);
}

static bool cache_remove_entry(mdns_cache_entry_t *entry)
{
    if (!entry) {
        return false;
    }

    mdns_cache_entry_t **entry_ptr = &s_cache;
    while (*entry_ptr) {
        if (*entry_ptr == entry) {
            *entry_ptr = entry->next;
            cache_entry_free(entry);
            return true;
        }
        entry_ptr = &(*entry_ptr)->next;
    }

    return false;
}

static bool cache_remove_entry_if_empty(mdns_cache_entry_t *entry)
{
    if (!entry || entry->addr_list || entry->service_cache_list || entry->addr_sync_records) {
        return false;
    }
    return cache_remove_entry(entry);
}

static mdns_cache_entry_t *cache_add_entry(const char *hostname, const esp_netif_t *esp_netif,
                                           mdns_ip_protocol_t ip_protocol)
{
    mdns_cache_entry_t *entry = mdns_mem_calloc(1, sizeof(mdns_cache_entry_t));
    if (!entry) {
        HOOK_MALLOC_FAILED;
        return NULL;
    }

    if (!mdns_utils_str_null_or_empty(hostname)) {
        entry->hostname = mdns_mem_strdup(hostname);
        if (!entry->hostname) {
            HOOK_MALLOC_FAILED;
            mdns_mem_free(entry);
            return NULL;
        }
    }

    entry->esp_netif = (esp_netif_t *)esp_netif;
    entry->ip_protocol = ip_protocol;
    entry->next = s_cache;
    s_cache = entry;
    return entry;
}

static mdns_cache_entry_t *cache_get_or_add_entry(const char *hostname, const esp_netif_t *esp_netif,
                                                  mdns_ip_protocol_t ip_protocol)
{
    mdns_cache_entry_t *entry = cache_find_entry(hostname, esp_netif, ip_protocol);
    return entry ? entry : cache_add_entry(hostname, esp_netif, ip_protocol);
}

static mdns_service_cache_t *cache_add_service(mdns_cache_entry_t *entry, const char *instance, const char *service,
                                               const char *proto)
{
    if (!entry) {
        return NULL;
    }

    mdns_service_cache_t *service_entry = mdns_mem_calloc(1, sizeof(mdns_service_cache_t));
    if (!service_entry) {
        HOOK_MALLOC_FAILED;
        return NULL;
    }

    if (!mdns_utils_str_null_or_empty(instance)) {
        service_entry->instance_name = mdns_mem_strdup(instance);
        if (!service_entry->instance_name) {
            HOOK_MALLOC_FAILED;
            service_entry_free(service_entry);
            return NULL;
        }
    }

    if (!mdns_utils_str_null_or_empty(service)) {
        service_entry->service = mdns_mem_strdup(service);
        if (!service_entry->service) {
            HOOK_MALLOC_FAILED;
            service_entry_free(service_entry);
            return NULL;
        }
    }

    if (!mdns_utils_str_null_or_empty(proto)) {
        service_entry->proto = mdns_mem_strdup(proto);
        if (!service_entry->proto) {
            HOOK_MALLOC_FAILED;
            service_entry_free(service_entry);
            return NULL;
        }
    }

    service_entry->next = entry->service_cache_list;
    entry->service_cache_list = service_entry;
    return service_entry;
}

/**
 * @brief Move a service cache from one cache entry to another.
 *
 * @param old_entry The old cache entry to move the service from.
 * @param new_entry The new cache entry to move the service to.
 * @param cache The service cache to move.
 *
 * @return true if the service cache was moved successfully, false otherwise.
 *
 * @note This function only moves the service cache and will not create or delete old entries.
 */
static bool cache_move_service(mdns_cache_entry_t *old_entry, mdns_cache_entry_t *new_entry, mdns_service_cache_t *cache)
{
    if (!old_entry || !new_entry || !cache) {
        return false;
    }

    mdns_service_cache_t **old_entry_cache = &old_entry->service_cache_list;

    while (*old_entry_cache) {
        if (*old_entry_cache == cache) {
            *old_entry_cache = cache->next;
            cache->next = new_entry->service_cache_list;
            new_entry->service_cache_list = cache;

            // Update the entry pointer for all expiration nodes of the service cache.
            for (mdns_cache_expiry_t *it = s_expiry; it; it = it->next) {
                if (it->service == cache) {
                    it->entry = new_entry;
                }
            }
            return true;
        }
        old_entry_cache = &(*old_entry_cache)->next;
    }

    ESP_LOGE(TAG, "No target service in old entry");
    return false;
}

static mdns_cache_update_result_t service_cache_update_subtype(mdns_cache_entry_t *entry, mdns_service_cache_t *service_entry,
                                                               const char *subtype, uint32_t ttl)
{
    if (!service_entry) {
        return MDNS_CACHE_ERROR;
    }
    if (mdns_utils_str_null_or_empty(subtype)) {
        return MDNS_CACHE_NO_CHANGE;
    }

    for (mdns_cache_subtype_t *it = service_entry->subtype_list; it; it = it->next) {
        if (mdns_utils_str_case_equal(it->subtype, subtype)) {
            bool changed = update_ttl(&it->ttl, ttl);
            expiry_schedule(MDNS_CACHE_RECORD_SUBTYPE, entry, service_entry, NULL, it);
            if (!changed) {
                return MDNS_CACHE_NO_CHANGE;
            }
            it->pending_sync = true;
            return MDNS_CACHE_UPDATED;
        }
    }

    mdns_cache_subtype_t *subtype_entry = mdns_mem_calloc(1, sizeof(mdns_cache_subtype_t));
    if (!subtype_entry) {
        HOOK_MALLOC_FAILED;
        return MDNS_CACHE_ERROR;
    }
    subtype_entry->subtype = mdns_mem_strdup(subtype);
    if (!subtype_entry->subtype) {
        HOOK_MALLOC_FAILED;
        mdns_mem_free(subtype_entry);
        return MDNS_CACHE_ERROR;
    }

    subtype_entry->ttl = cache_clamp_ttl(ttl);
    if (!expiry_new(MDNS_CACHE_RECORD_SUBTYPE, entry, service_entry, NULL, subtype_entry)) {
        mdns_mem_free(subtype_entry->subtype);
        mdns_mem_free(subtype_entry);
        return MDNS_CACHE_ERROR;
    }
    expiry_schedule(MDNS_CACHE_RECORD_SUBTYPE, entry, service_entry, NULL, subtype_entry);
    subtype_entry->pending_sync = true;
    subtype_entry->next = service_entry->subtype_list;
    service_entry->subtype_list = subtype_entry;
    return MDNS_CACHE_UPDATED;
}

static mdns_cache_subtype_t *service_cache_find_subtype(const mdns_service_cache_t *service_entry, const char *subtype)
{
    if (!service_entry || mdns_utils_str_null_or_empty(subtype)) {
        return NULL;
    }

    for (mdns_cache_subtype_t *it = service_entry->subtype_list; it; it = it->next) {
        if (mdns_utils_str_case_equal(it->subtype, subtype)) {
            return it;
        }
    }
    return NULL;
}

const mdns_cache_subtype_t *mdns_priv_cache_service_find_subtype(const mdns_service_cache_t *service, const char *subtype)
{
    return service_cache_find_subtype(service, subtype);
}

static void cache_remove_service_if_empty(mdns_cache_entry_t *entry, mdns_service_cache_t *service_entry)
{
    if (!entry || !service_cache_is_empty(service_entry)) {
        return;
    }

    mdns_service_cache_t **service_entry_ptr = &entry->service_cache_list;
    while (*service_entry_ptr) {
        if (*service_entry_ptr == service_entry) {
            *service_entry_ptr = service_entry->next;
            service_entry_free(service_entry);
            cache_remove_entry_if_empty(entry);
            return;
        }
        service_entry_ptr = &(*service_entry_ptr)->next;
    }
}

static bool cache_service_has_consumer(const mdns_service_cache_t *service, mdns_cache_record_mask_t record_mask)
{
    return service && mdns_priv_browse_has_service(service->instance_name, service->service, service->proto, record_mask);
}

static bool cache_record_has_consumer(const mdns_cache_expiry_t *node)
{
    switch (node->record_mask) {
    case MDNS_CACHE_RECORD_PTR:
        // Base PTR is only consumed by browses without subtype
        return node->service && !node->subtype
               && mdns_priv_browse_has_subtype(node->service->service, node->service->proto, NULL);
    case MDNS_CACHE_RECORD_SUBTYPE:
        return node->service && node->subtype
               && mdns_priv_browse_has_subtype(node->service->service, node->service->proto, node->subtype->subtype);
    case MDNS_CACHE_RECORD_ADDR: {
        if (!node->addr || !node->entry) {
            return false;
        }

        mdns_browse_type_t type = MDNS_BROWSE_TYPE_SERVICE;
        if (node->addr->addr.type == ESP_IPADDR_TYPE_V4) {
            type = MDNS_BROWSE_TYPE_RECORD_A;
        } else if (node->addr->addr.type == ESP_IPADDR_TYPE_V6) {
            type = MDNS_BROWSE_TYPE_RECORD_AAAA;
        }

        if (mdns_priv_browse_has_hostname(node->entry->hostname, type)) {
            return true;
        }
        for (const mdns_service_cache_t *it = node->entry->service_cache_list; it; it = it->next) {
            if (cache_service_has_consumer(it, node->record_mask)) {
                return true;
            }
        }
        return false;
    }
    default:
        return cache_service_has_consumer(node->service, node->record_mask);
    }
}

static void notify_ptr_removed(const mdns_cache_entry_t *entry, const mdns_service_cache_t *service, const mdns_cache_subtype_t *subtype)
{
    if (!mdns_priv_browse_notify_record_removed_from_cache(entry, service, subtype, subtype ? MDNS_CACHE_RECORD_SUBTYPE : MDNS_CACHE_RECORD_PTR)) {
        ESP_LOGE(TAG, "Failed to notify browse PTR goodbye");
    }
}

mdns_cache_update_result_t mdns_priv_cache_update_ptr(const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                                      const char *instance, const char *service, const char *proto,
                                                      const char *subtype, uint32_t ttl)
{
    if (mdns_utils_str_null_or_empty(instance) || mdns_utils_str_null_or_empty(service)
            || mdns_utils_str_null_or_empty(proto)) {
        return MDNS_CACHE_NO_CHANGE;
    }

    mdns_cache_entry_t *owner_entry = NULL;
    mdns_service_cache_t *service_entry = cache_find_service(esp_netif, ip_protocol, instance,
                                                             service, proto, &owner_entry);
    mdns_cache_update_result_t result = MDNS_CACHE_NO_CHANGE;
    bool new_service = false;
    const bool base_ptr_updated = mdns_utils_str_null_or_empty(subtype);

    if (ttl == 0) {
        if (!service_entry) {
            return MDNS_CACHE_NO_CHANGE;
        }

        if (base_ptr_updated) {
            if (!service_entry->ptr_present) {
                return MDNS_CACHE_NO_CHANGE;
            }
            service_entry->ptr_ttl = 0;
            expiry_schedule(MDNS_CACHE_RECORD_PTR, owner_entry, service_entry, NULL, NULL);
        } else {
            mdns_cache_subtype_t *subtype_entry = service_cache_find_subtype(service_entry, subtype);
            if (!subtype_entry) {
                return MDNS_CACHE_NO_CHANGE;
            }
            subtype_entry->ttl = 0;
            expiry_schedule(MDNS_CACHE_RECORD_SUBTYPE, owner_entry, service_entry, NULL, subtype_entry);
        }
        return MDNS_CACHE_UPDATED;
    }

    ttl = cache_clamp_ttl(ttl);

    if (!service_entry) {
        // Uncached PTR records will all be stored in hostname == NULL entry temporarily
        owner_entry = cache_get_or_add_entry(NULL, esp_netif, ip_protocol);
        if (!owner_entry) {
            return MDNS_CACHE_ERROR;
        }

        service_entry = cache_add_service(owner_entry, instance, service, proto);
        if (!service_entry) {
            cache_remove_entry_if_empty(owner_entry);
            return MDNS_CACHE_ERROR;
        }
        new_service = true;
    }

    if (base_ptr_updated) {
        if (!service_entry->ptr_present && !expiry_new(MDNS_CACHE_RECORD_PTR, owner_entry, service_entry, NULL, NULL)) {
            cache_remove_service_if_empty(owner_entry, service_entry);
            return MDNS_CACHE_ERROR;
        }
        bool changed = !service_entry->ptr_present;
        service_entry->ptr_present = true;
        changed |= update_ttl(&service_entry->ptr_ttl, ttl);
        expiry_schedule(MDNS_CACHE_RECORD_PTR, owner_entry, service_entry, NULL, NULL);
        if (changed) {
            result = MDNS_CACHE_UPDATED;
        }
    } else {
        result = service_cache_update_subtype(owner_entry, service_entry, subtype, ttl);
        if (result == MDNS_CACHE_ERROR) {
            cache_remove_service_if_empty(owner_entry, service_entry);
            return MDNS_CACHE_ERROR;
        }
    }

    if (new_service) {
        result = MDNS_CACHE_ADDED;
    }
    service_cache_mark_sync_out(service_entry, result,
                                base_ptr_updated ? MDNS_CACHE_RECORD_PTR : MDNS_CACHE_RECORD_SUBTYPE);
    return result;
}

static mdns_cache_update_result_t service_cache_srv_update(mdns_service_cache_t *cache, uint16_t priority, uint16_t weight,
                                                           uint16_t port, uint32_t ttl)
{
    mdns_cache_update_result_t result = MDNS_CACHE_NO_CHANGE;

    if (!cache->srv_present) {
        cache->srv_present = true;
        result = MDNS_CACHE_UPDATED;
    }
    if (cache->priority != priority) {
        cache->priority = priority;
        result = MDNS_CACHE_UPDATED;
    }
    if (cache->weight != weight) {
        cache->weight = weight;
        result = MDNS_CACHE_UPDATED;
    }
    if (cache->port != port) {
        cache->port = port;
        result = MDNS_CACHE_UPDATED;
    }
    if (update_ttl(&cache->srv_ttl, ttl)) {
        result = MDNS_CACHE_UPDATED;
    }

    return result;
}

mdns_cache_update_result_t mdns_priv_cache_update_srv(const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                                      const char *hostname, const char *instance, const char *service,
                                                      const char *proto, uint16_t priority, uint16_t weight,
                                                      uint16_t port, uint32_t ttl)
{
    mdns_cache_entry_t *owner_entry = NULL;
    mdns_service_cache_t *service_entry = cache_find_service(esp_netif, ip_protocol, instance, service,
                                                             proto, &owner_entry);
    mdns_cache_entry_t *host_entry = NULL;
    mdns_cache_update_result_t result = MDNS_CACHE_NO_CHANGE;

    if (ttl == 0) {
        if (!service_entry || !service_entry->srv_present) {
            return MDNS_CACHE_NO_CHANGE;
        }

        service_entry->srv_ttl = 0;
        expiry_schedule(MDNS_CACHE_RECORD_SRV, owner_entry, service_entry, NULL, NULL);
        return MDNS_CACHE_UPDATED;
    }

    ttl = cache_clamp_ttl(ttl);

    if (owner_entry && mdns_utils_str_case_equal(owner_entry->hostname, hostname)) {
        host_entry = owner_entry;
    } else {
        host_entry = cache_get_or_add_entry(hostname, esp_netif, ip_protocol);
        if (!host_entry) {
            return MDNS_CACHE_ERROR;
        }
    }

    if (!service_entry) {
        service_entry = cache_add_service(host_entry, instance, service, proto);
        if (!service_entry) {
            cache_remove_entry_if_empty(host_entry);
            return MDNS_CACHE_ERROR;
        }
        result = MDNS_CACHE_ADDED;
    } else if (owner_entry != host_entry) {
        if (!cache_move_service(owner_entry, host_entry, service_entry)) {
            cache_remove_entry_if_empty(host_entry);
            return MDNS_CACHE_ERROR;
        }
        result = MDNS_CACHE_UPDATED;
    }

    if (!service_entry->srv_present) {
        // If the expiry creation failed, move the service cache back if host_entry is not NULL, otherwise remove the service cache.
        if (!expiry_new(MDNS_CACHE_RECORD_SRV, host_entry, service_entry, NULL, NULL)) {
            ESP_LOGE(TAG, "Failed to create SRV expiry");
            if (owner_entry) {
                (void)cache_move_service(host_entry, owner_entry, service_entry);
                cache_remove_entry_if_empty(host_entry);
            } else {
                cache_remove_service_if_empty(host_entry, service_entry);
            }
            return MDNS_CACHE_ERROR;
        }
    }
    cache_remove_entry_if_empty(owner_entry);

    mdns_cache_update_result_t srv_result = service_cache_srv_update(service_entry, priority, weight, port, ttl);
    expiry_schedule(MDNS_CACHE_RECORD_SRV, host_entry, service_entry, NULL, NULL);
    if (result == MDNS_CACHE_NO_CHANGE) {
        result = srv_result;
    }

    service_cache_mark_sync_out(service_entry, result, MDNS_CACHE_RECORD_SRV);
    return result;
}

static bool txt_item_equal(const mdns_txt_linked_item_t *a, const mdns_txt_linked_item_t *b)
{
    if (!a || !b || !mdns_utils_str_case_equal(a->key, b->key)) {
        return false;
    }
    if (a->value_len != b->value_len) {
        return false;
    }
    if (!a->value && !b->value) {
        return true;
    }
    return a->value && b->value && memcmp(a->value, b->value, a->value_len) == 0;
}

static bool txt_list_contains(const mdns_txt_linked_item_t *txt_list, const mdns_txt_linked_item_t *item)
{
    while (txt_list) {
        if (txt_item_equal(txt_list, item)) {
            return true;
        }
        txt_list = txt_list->next;
    }
    return false;
}

static size_t txt_list_count(const mdns_txt_linked_item_t *txt_list)
{
    size_t count = 0;
    while (txt_list) {
        count++;
        txt_list = txt_list->next;
    }
    return count;
}

static bool txt_list_equal(const mdns_txt_linked_item_t *a, const mdns_txt_linked_item_t *b)
{
    if (a == b) {
        return true;
    }

    if (txt_list_count(a) != txt_list_count(b)) {
        return false;
    }

    for (const mdns_txt_linked_item_t *it = a; it; it = it->next) {
        if (!txt_list_contains(b, it)) {
            return false;
        }
    }

    return true;
}

static mdns_cache_update_result_t service_cache_txt_update(mdns_service_cache_t *service_entry,
                                                           mdns_txt_linked_item_t *new_txt, uint32_t ttl)
{
    if (!service_entry) {
        mdns_utils_free_txt_linked_list(new_txt);
        return MDNS_CACHE_ERROR;
    }

    if (txt_list_equal(service_entry->txt_list, new_txt) && service_entry->txt_present
            && !update_ttl(&service_entry->txt_ttl, ttl)) {
        mdns_utils_free_txt_linked_list(new_txt);
        return MDNS_CACHE_NO_CHANGE;
    }

    service_entry->txt_present = true;
    service_entry->txt_ttl = ttl;
    mdns_txt_linked_item_t *old_txt = service_entry->txt_list;
    service_entry->txt_list = new_txt;
    mdns_utils_free_txt_linked_list(old_txt);
    return MDNS_CACHE_UPDATED;
}

mdns_cache_update_result_t mdns_priv_cache_update_txt(const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                                      const char *instance, const char *service, const char *proto,
                                                      mdns_txt_linked_item_t *txt, uint32_t ttl)
{
    mdns_cache_entry_t *owner_entry = NULL;
    mdns_service_cache_t *service_entry = cache_find_service(esp_netif, ip_protocol, instance,
                                                             service, proto, &owner_entry);
    mdns_cache_update_result_t result = MDNS_CACHE_NO_CHANGE;
    bool new_service = false;

    if (ttl == 0) {
        mdns_utils_free_txt_linked_list(txt);
        if (!service_entry || !service_entry->txt_present) {
            return MDNS_CACHE_NO_CHANGE;
        }

        service_entry->txt_ttl = 0;
        expiry_schedule(MDNS_CACHE_RECORD_TXT, owner_entry, service_entry, NULL, NULL);
        return MDNS_CACHE_UPDATED;
    }

    ttl = cache_clamp_ttl(ttl);

    if (!service_entry) {
        owner_entry = cache_get_or_add_entry(NULL, esp_netif, ip_protocol);
        if (!owner_entry) {
            mdns_utils_free_txt_linked_list(txt);
            return MDNS_CACHE_ERROR;
        }

        service_entry = cache_add_service(owner_entry, instance, service, proto);
        if (!service_entry) {
            cache_remove_entry_if_empty(owner_entry);
            mdns_utils_free_txt_linked_list(txt);
            return MDNS_CACHE_ERROR;
        }

        new_service = true;
    }

    if (!service_entry->txt_present) {
        if (!expiry_new(MDNS_CACHE_RECORD_TXT, owner_entry, service_entry, NULL, NULL)) {
            ESP_LOGE(TAG, "Failed to create TXT expiry");
            cache_remove_service_if_empty(owner_entry, service_entry);
            mdns_utils_free_txt_linked_list(txt);
            return MDNS_CACHE_ERROR;
        }
    }

    result = service_cache_txt_update(service_entry, txt, ttl);
    expiry_schedule(MDNS_CACHE_RECORD_TXT, owner_entry, service_entry, NULL, NULL);
    if (new_service) {
        result = MDNS_CACHE_ADDED;
    }

    service_cache_mark_sync_out(service_entry, result, MDNS_CACHE_RECORD_TXT);
    return result;
}

/**
 * @brief Map an address family to its cache record mask.
 */
static mdns_cache_record_type_t get_addr_cache_record_type(const esp_ip_addr_t *addr)
{
    if (addr) {
        if (addr->type == ESP_IPADDR_TYPE_V4) {
            return MDNS_CACHE_RECORD_A;
        }
        if (addr->type == ESP_IPADDR_TYPE_V6) {
            return MDNS_CACHE_RECORD_AAAA;
        }
    }
    return MDNS_CACHE_RECORD_INVALID;
}

static mdns_cache_update_result_t cache_update_addr(const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                                    const char *hostname, const esp_ip_addr_t *addr, uint32_t ttl,
                                                    bool create_if_absent)
{
    mdns_cache_entry_t *entry = NULL;
    bool addr_added = false;
    bool ttl_changed = false;
    mdns_cache_update_result_t result = MDNS_CACHE_NO_CHANGE;
    mdns_cache_record_type_t record = get_addr_cache_record_type(addr);
    if (record == MDNS_CACHE_RECORD_INVALID) {
        return MDNS_CACHE_ERROR;
    }

    if (ttl == 0) {
        entry = cache_find_entry(hostname, esp_netif, ip_protocol);
        if (!entry) {
            return MDNS_CACHE_NO_CHANGE;
        }

        // Remove addr
        for (mdns_cache_addr_t *it = entry->addr_list; it; it = it->next) {
            if (addr_equal(&it->addr, addr)) {
                it->ttl = 0;
                expiry_schedule(MDNS_CACHE_RECORD_ADDR, entry, NULL, it, NULL);
                return MDNS_CACHE_UPDATED;
            }
        }

        return MDNS_CACHE_NO_CHANGE;
    }

    ttl = cache_clamp_ttl(ttl);

    entry = create_if_absent ? cache_get_or_add_entry(hostname, esp_netif, ip_protocol)
            : cache_find_entry(hostname, esp_netif, ip_protocol);
    if (!entry) {
        return create_if_absent ? MDNS_CACHE_ERROR : MDNS_CACHE_NO_CHANGE;
    }

    mdns_cache_addr_t **addr_link = &entry->addr_list;
    mdns_cache_addr_t *addr_entry = NULL;
    while (*addr_link) {
        if (addr_equal(&(*addr_link)->addr, addr)) {
            addr_entry = *addr_link;
            ttl_changed = update_ttl(&(*addr_link)->ttl, ttl);
            expiry_schedule(MDNS_CACHE_RECORD_ADDR, entry, NULL, addr_entry, NULL);
            break;
        }
        addr_link = &(*addr_link)->next;
    }

    if (!addr_entry) {
        mdns_cache_addr_t *new_addr = mdns_mem_calloc(1, sizeof(mdns_cache_addr_t));
        if (!new_addr) {
            HOOK_MALLOC_FAILED;
            cache_remove_entry_if_empty(entry);
            return MDNS_CACHE_ERROR;
        }

        if (!expiry_new(MDNS_CACHE_RECORD_ADDR, entry, NULL, new_addr, NULL)) {
            ESP_LOGE(TAG, "Failed to create ADDR expiry");
            mdns_mem_free(new_addr);
            cache_remove_entry_if_empty(entry);
            return MDNS_CACHE_ERROR;
        }
        new_addr->addr = *addr;
        new_addr->ttl = ttl;
        expiry_schedule(MDNS_CACHE_RECORD_ADDR, entry, NULL, new_addr, NULL);
        new_addr->next = entry->addr_list;
        entry->addr_list = new_addr;
        addr_added = true;
    }

    result = (addr_added || ttl_changed) ? MDNS_CACHE_UPDATED : MDNS_CACHE_NO_CHANGE;
    if (result == MDNS_CACHE_UPDATED) {
        entry->addr_sync_records |= record;
        s_sync_pending = true;
    }
    for (mdns_service_cache_t *service = entry->service_cache_list; service; service = service->next) {
        service_cache_mark_sync_out(service, result, MDNS_CACHE_RECORD_ADDR);
    }

    return result;
}

mdns_cache_update_result_t mdns_priv_cache_update_addr(const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                                       const char *hostname, const esp_ip_addr_t *addr, uint32_t ttl)
{
    return cache_update_addr(esp_netif, ip_protocol, hostname, addr, ttl, true);
}

mdns_cache_update_result_t mdns_priv_cache_update_existing_addr(const esp_netif_t *esp_netif, mdns_ip_protocol_t ip_protocol,
                                                                const char *hostname, const esp_ip_addr_t *addr, uint32_t ttl)
{
    mdns_cache_entry_t *entry = cache_find_entry(hostname, esp_netif, ip_protocol);
    if (!entry) {
        return MDNS_CACHE_NO_CHANGE;
    }

    // Only update ADDR records if consumers exist
    for (const mdns_service_cache_t *service = entry->service_cache_list; service; service = service->next) {
        // Allow additional A/AAAA records in SRV response to be stored in cache
        if (cache_service_has_consumer(service, MDNS_CACHE_RECORD_SRV | MDNS_CACHE_RECORD_ADDR)) {
            return cache_update_addr(esp_netif, ip_protocol, hostname, addr, ttl, false);
        }
    }
    return MDNS_CACHE_NO_CHANGE;
}

void mdns_priv_cache_remove_expired_records(int64_t now_us)
{
    if (!s_expiry || s_expiry->next_action_us > now_us) {
        return;
    }

    mdns_cache_expiry_t **link = &s_expiry;
    while (*link && (*link)->next_action_us <= now_us) {
        mdns_cache_expiry_t *node = *link;
        if (node->refresh_state != MDNS_CACHE_REFRESH_EXPIRE) {
            link = &node->next;
            continue;
        }
        *link = node->next;

        mdns_cache_addr_t *addr = node->addr;
        mdns_cache_subtype_t *subtype = node->subtype;
        mdns_cache_entry_t *entry = node->entry;
        mdns_service_cache_t *service = node->service;
        mdns_cache_record_mask_t record = node->record_mask;

        switch (record) {
        case MDNS_CACHE_RECORD_PTR:
            if (!service) {
                mdns_mem_free(node);
                continue;
            }
            service->ptr_present = false;
            service->ptr_ttl = 0;
            notify_ptr_removed(entry, service, NULL);
            break;
        case MDNS_CACHE_RECORD_SUBTYPE: {
            if (!service || !subtype) {
                mdns_mem_free(node);
                continue;
            }
            notify_ptr_removed(entry, service, subtype);
            queueDetach(mdns_cache_subtype_t, service->subtype_list, subtype);
            mdns_mem_free(subtype->subtype);
            mdns_mem_free(subtype);
            break;
        }
        case MDNS_CACHE_RECORD_SRV:
            if (!service) {
                mdns_mem_free(node);
                continue;
            }
            if (!mdns_priv_browse_notify_record_removed_from_cache(entry, service, NULL, MDNS_CACHE_RECORD_SRV)) {
                ESP_LOGE(TAG, "Failed to notify SRV expiration");
            }
            service->srv_present = false;
            service->priority = 0;
            service->weight = 0;
            service->port = 0;
            service->srv_ttl = 0;
            break;
        case MDNS_CACHE_RECORD_TXT:
            if (!service) {
                mdns_mem_free(node);
                continue;
            }
            if (!mdns_priv_browse_notify_record_removed_from_cache(entry, service, NULL, MDNS_CACHE_RECORD_TXT)) {
                ESP_LOGE(TAG, "Failed to notify TXT expiration");
            }
            service->txt_present = false;
            mdns_utils_free_txt_linked_list(service->txt_list);
            service->txt_list = NULL;
            service->txt_ttl = 0;
            break;
        case MDNS_CACHE_RECORD_ADDR: {
            if (!addr) {
                mdns_mem_free(node);
                continue;
            }
            mdns_cache_record_type_t addr_record = get_addr_cache_record_type(&addr->addr);
            queueDetach(mdns_cache_addr_t, entry->addr_list, addr);
            mdns_mem_free(addr);

            // address removal notification and empty entry cleanup will be handled in `mdns_priv_cache_process_sync()`
            entry->addr_sync_records |= (mdns_cache_record_mask_t)addr_record;
            s_sync_pending = true;
            for (mdns_service_cache_t *it = entry->service_cache_list; it; it = it->next) {
                service_cache_mark_sync_out(it, MDNS_CACHE_UPDATED, MDNS_CACHE_RECORD_ADDR);
            }
            break;
        }
        }

        if (service && service_cache_is_empty(service)) {
            cache_remove_service_if_empty(entry, service);
        } else if ((record & (MDNS_CACHE_RECORD_PTR | MDNS_CACHE_RECORD_SUBTYPE)) == 0) {
            // PTR removal is already reported through the goodbye path.
            service_cache_mark_sync_out(service, MDNS_CACHE_UPDATED, record);
        }
        mdns_mem_free(node);

        // In case user removed browse item in callback and some cache are set to `MDNS_CACHE_REFRESH_EXPIRE`
        link = &s_expiry;
    }
}

void mdns_priv_cache_trim_unsubscribed_records(int64_t now_us)
{
    const int64_t deadline = now_us + (int64_t)MDNS_CACHE_UNSUBSCRIBED_GRACE_SEC * MDNS_US_PER_SEC;
    mdns_cache_expiry_t **link = &s_expiry;
    mdns_cache_expiry_t *reinsert_list_head = NULL;
    mdns_cache_expiry_t *reinsert_list_tail = NULL;

    while (*link) {
        mdns_cache_expiry_t *node = *link;
        if ((node->refresh_state == MDNS_CACHE_REFRESH_EXPIRE && node->next_action_us <= deadline) || cache_record_has_consumer(node)) {
            link = &node->next;
            continue;
        }
        *link = node->next;

        const int64_t original_expire_at_us = node->last_updated_at_us + (int64_t)expiry_get_ttl(node) * MDNS_US_PER_SEC;
        node->refresh_state = MDNS_CACHE_REFRESH_EXPIRE;
        node->next = NULL;

        if (!reinsert_list_head) {
            node->next_action_us = original_expire_at_us < deadline ? original_expire_at_us : deadline;
            reinsert_list_head = node;
            reinsert_list_tail = node;
            continue;
        }

        if (original_expire_at_us < deadline) {
            node->next_action_us = original_expire_at_us;
            expiry_insert_into_sorted_list(&reinsert_list_head, node);
            if (!node->next) {
                reinsert_list_tail = node;
            }
        } else {
            node->next_action_us = deadline;
            reinsert_list_tail->next = node;
            reinsert_list_tail = node;
        }
    }

    expiry_merge_sorted_list(reinsert_list_head);
}

void mdns_priv_cache_reschedule_subscribed_records(int64_t now_us)
{
    mdns_cache_expiry_t **link = &s_expiry;
    mdns_cache_expiry_t *reinsert_list_head = NULL;

    while (*link) {
        mdns_cache_expiry_t *node = *link;
        if (node->refresh_state != MDNS_CACHE_REFRESH_EXPIRE) {
            link = &node->next;
            continue;
        }

        const uint32_t ttl = expiry_get_ttl(node);
        if (ttl == 0 || !cache_record_has_consumer(node)) {
            link = &node->next;
            continue;
        }

        *link = node->next;
        node->next = NULL;
        expiry_plan_next_action(node, MDNS_CACHE_REFRESH_80_PERCENT, now_us);
        expiry_insert_into_sorted_list(&reinsert_list_head, node);
    }

    expiry_merge_sorted_list(reinsert_list_head);
}

/**
 * @brief Fill expiry node information from `node` to cache refresh question `q`.
 */
static bool build_refresh_question(const mdns_cache_expiry_t *node, mdns_out_question_t *q)
{
    memset(q, 0, sizeof(*q));
    q->unicast = false;
    q->domain = MDNS_UTILS_DEFAULT_DOMAIN;

    switch (node->record_mask) {
    case MDNS_CACHE_RECORD_PTR:
        if (!node->service || mdns_utils_str_null_or_empty(node->service->service)
                || mdns_utils_str_null_or_empty(node->service->proto)) {
            return false;
        }
        q->type = MDNS_TYPE_PTR;
        q->service = node->service->service;
        q->proto = node->service->proto;
        return true;
    case MDNS_CACHE_RECORD_SUBTYPE:
        if (!node->service || !node->subtype || mdns_utils_str_null_or_empty(node->subtype->subtype)
                || mdns_utils_str_null_or_empty(node->service->service)
                || mdns_utils_str_null_or_empty(node->service->proto)) {
            return false;
        }
        q->type = MDNS_TYPE_PTR;
        q->service = node->service->service;
        q->proto = node->service->proto;
        q->subtype = node->subtype->subtype;
        return true;
    case MDNS_CACHE_RECORD_SRV:
    case MDNS_CACHE_RECORD_TXT:
        if (!node->service || mdns_utils_str_null_or_empty(node->service->instance_name)
                || mdns_utils_str_null_or_empty(node->service->service)
                || mdns_utils_str_null_or_empty(node->service->proto)) {
            return false;
        }
        q->type = (node->record_mask == MDNS_CACHE_RECORD_SRV) ? MDNS_TYPE_SRV : MDNS_TYPE_TXT;
        q->host = node->service->instance_name;
        q->service = node->service->service;
        q->proto = node->service->proto;
        return true;
    case MDNS_CACHE_RECORD_ADDR:
        if (!node->entry || !node->addr || mdns_utils_str_null_or_empty(node->entry->hostname)) {
            return false;
        }
        if (node->addr->addr.type == ESP_IPADDR_TYPE_V4) {
            q->type = MDNS_TYPE_A;
        } else if (node->addr->addr.type == ESP_IPADDR_TYPE_V6) {
            q->type = MDNS_TYPE_AAAA;
        } else {
            return false;
        }
        q->host = node->entry->hostname;
        return true;
    default:
        return false;
    }
}

/**
 * @brief Alloc a new question item, copy the content of `new_question`, and append to cache refresh queue `head`.
 */
static void refresh_queue_append(mdns_out_question_t **head, const mdns_out_question_t *new_question)
{
    mdns_out_question_t **tail = head;
    for (mdns_out_question_t *it = *head; it; it = it->next) {
        if (it->type == new_question->type
                && mdns_utils_str_case_equal_nullable(it->host, new_question->host)
                && mdns_utils_str_case_equal_nullable(it->service, new_question->service)
                && mdns_utils_str_case_equal_nullable(it->proto, new_question->proto)
                && mdns_utils_str_case_equal_nullable(it->subtype, new_question->subtype)) {
            return;
        }
        tail = &it->next;
    }

    mdns_out_question_t *q = mdns_mem_calloc(1, sizeof(mdns_out_question_t));
    if (!q) {
        HOOK_MALLOC_FAILED;
        return;
    }
    *q = *new_question;
    q->next = NULL;
    *tail = q;
}

/**
 * @brief Send and free the queued questions of all interfaces.
 */
static void refresh_queues_send(mdns_out_question_t *queues[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX])
{
    for (mdns_if_t i = 0; i < MDNS_MAX_INTERFACES; i++) {
        for (mdns_ip_protocol_t j = 0; j < MDNS_IP_PROTOCOL_MAX; j++) {
            if (queues[i][j]) {
                mdns_priv_query_send_questions(queues[i][j], i, j);
                queueFree(mdns_out_question_t, queues[i][j]);
            }
        }
    }
}

void mdns_priv_cache_refresh_records(int64_t now_us)
{
    if (!s_expiry || s_expiry->next_action_us > now_us) {
        return;
    }

    mdns_out_question_t *queues[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX] = {0};
    mdns_cache_expiry_t *reinsert_list_head = NULL;
    mdns_cache_expiry_t **link = &s_expiry;

    while (*link && (*link)->next_action_us <= now_us) {
        mdns_cache_expiry_t *node = *link;
        if (node->refresh_state == MDNS_CACHE_REFRESH_EXPIRE) {
            link = &node->next;
            continue;
        }

        *link = node->next;
        node->next = NULL;

        if (!cache_record_has_consumer(node)) {
            expiry_plan_next_action(node, MDNS_CACHE_REFRESH_EXPIRE, now_us);
            expiry_insert_into_sorted_list(&reinsert_list_head, node);
            continue;
        }

        const mdns_if_t mdns_if = mdns_priv_get_if_from_netif(node->entry ? node->entry->esp_netif : NULL);
        const mdns_ip_protocol_t ip_proto = node->entry ? node->entry->ip_protocol : MDNS_IP_PROTOCOL_MAX;
        mdns_out_question_t question = {0};
        if (mdns_if < MDNS_MAX_INTERFACES && ip_proto < MDNS_IP_PROTOCOL_MAX && build_refresh_question(node, &question)) {
            refresh_queue_append(&queues[mdns_if][ip_proto], &question);
        }

        expiry_plan_next_action(node, (mdns_cache_refresh_stage_t)(node->refresh_state + 1), now_us);
        expiry_insert_into_sorted_list(&reinsert_list_head, node);
    }

    expiry_merge_sorted_list(reinsert_list_head);
    refresh_queues_send(queues);
}

/**
 * @brief Get the record that a browse needs next to resolve a service, but that is not cached.
 *
 * @return MDNS_CACHE_RECORD_SRV, MDNS_CACHE_RECORD_ADDR if the SRV record is cached but the host has no address,
 *         or MDNS_CACHE_RECORD_INVALID if nothing is missing or no browse uses it (e.g. PTR-only browses).
 */
static mdns_cache_record_mask_t cache_service_missing_record(const mdns_cache_entry_t *entry, const mdns_service_cache_t *service)
{
    mdns_cache_record_mask_t missing = MDNS_CACHE_RECORD_INVALID;
    if (!service->srv_present) {
        missing = MDNS_CACHE_RECORD_SRV;
    } else if (!entry->addr_list) {
        missing = MDNS_CACHE_RECORD_ADDR;
    }
    return cache_service_has_consumer(service, missing) ? missing : MDNS_CACHE_RECORD_INVALID;
}

/**
 * @brief Queue the questions for the missing record of a service, see `cache_service_missing_record()`.
 */
static void resolve_queue_append(mdns_out_question_t **head, const mdns_cache_entry_t *entry, const mdns_service_cache_t *service)
{
    mdns_out_question_t question = { .domain = MDNS_UTILS_DEFAULT_DOMAIN };

    if (service->resolve_records == MDNS_CACHE_RECORD_SRV) {
        question.type = MDNS_TYPE_SRV;
        question.host = service->instance_name;
        question.service = service->service;
        question.proto = service->proto;
        refresh_queue_append(head, &question);
        // Responders don't have to add the TXT record to an SRV answer
        if (!service->txt_present && cache_service_has_consumer(service, MDNS_CACHE_RECORD_TXT)) {
            question.type = MDNS_TYPE_TXT;
            refresh_queue_append(head, &question);
        }
        return;
    }

    question.host = entry->hostname;
#ifdef CONFIG_LWIP_IPV4
    question.type = MDNS_TYPE_A;
    refresh_queue_append(head, &question);
#endif
#ifdef CONFIG_LWIP_IPV6
    question.type = MDNS_TYPE_AAAA;
    refresh_queue_append(head, &question);
#endif
}

void mdns_priv_cache_resolve_services(int64_t now_us)
{
    const int64_t min_interval_us = MDNS_CACHE_RESOLVE_MIN_INTERVAL_SEC * MDNS_US_PER_SEC;
    if (!s_cache || now_us < s_next_resolve_us) {
        return;
    }
    s_next_resolve_us = now_us + min_interval_us;

    mdns_out_question_t *queues[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX] = {0};

    for (const mdns_cache_entry_t *entry = s_cache; entry; entry = entry->next) {
        const mdns_if_t mdns_if = mdns_priv_get_if_from_netif(entry->esp_netif);
        const bool can_send = mdns_if < MDNS_MAX_INTERFACES && entry->ip_protocol < MDNS_IP_PROTOCOL_MAX
                              && mdns_priv_pcb_is_inited(mdns_if, entry->ip_protocol);

        for (mdns_service_cache_t *service = entry->service_cache_list; service; service = service->next) {
            const bool has_ptr = service->ptr_present || service->subtype_list;
            const mdns_cache_record_mask_t missing = has_ptr ? cache_service_missing_record(entry, service)
                                                     : MDNS_CACHE_RECORD_INVALID;

            // Restart the backoff when another record is missing, or while the interface is down. The first query is
            // delayed, since the record may already be on its way, e.g. as an answer to the PTR query of a browse.
            if (missing != service->resolve_records || !can_send) {
                service->resolve_records = missing;
                service->resolve_attempts = 0;
                service->resolve_due_us = now_us + min_interval_us;
                continue;
            }
            if (missing == MDNS_CACHE_RECORD_INVALID || now_us < service->resolve_due_us) {
                continue;
            }

            resolve_queue_append(&queues[mdns_if][entry->ip_protocol], entry, service);

            // 1, 2, 4, ... seconds, up to the maximum
            int64_t interval_sec = (int64_t)MDNS_CACHE_RESOLVE_MIN_INTERVAL_SEC << service->resolve_attempts;
            if (interval_sec >= MDNS_CACHE_RESOLVE_MAX_INTERVAL_SEC) {
                interval_sec = MDNS_CACHE_RESOLVE_MAX_INTERVAL_SEC;
            } else {
                service->resolve_attempts++;
            }
            service->resolve_due_us = now_us + interval_sec * MDNS_US_PER_SEC;
        }
    }

    refresh_queues_send(queues);
}

void mdns_priv_cache_clear(void)
{
    while (s_cache) {
        mdns_cache_entry_t *entry = s_cache;
        s_cache = s_cache->next;
        cache_entry_free(entry);
    }
    while (s_expiry) {
        mdns_cache_expiry_t *node = s_expiry;
        s_expiry = s_expiry->next;
        mdns_mem_free(node);
    }
    s_sync_pending = false;
    s_next_resolve_us = 0;
}

static bool project_txt(const mdns_txt_linked_item_t *txt_list, mdns_txt_item_t **out_txt, uint8_t **out_value_len,
                        size_t *out_count)
{
    esp_err_t __attribute__((unused))ret = ESP_OK;
    *out_txt = NULL;
    *out_value_len = NULL;
    *out_count = 0;

    size_t count = 0;
    for (const mdns_txt_linked_item_t *txt = txt_list; txt; txt = txt->next) {
        count++;
    }
    if (count == 0) {
        return true;
    }

    mdns_txt_item_t *txt_items = mdns_mem_calloc(count, sizeof(mdns_txt_item_t));
    if (!txt_items) {
        HOOK_MALLOC_FAILED;
        return false;
    }
    uint8_t *value_len = mdns_mem_calloc(count, sizeof(uint8_t));
    if (!value_len) {
        HOOK_MALLOC_FAILED;
        mdns_mem_free(txt_items);
        return false;
    }

    size_t i = 0;
    for (const mdns_txt_linked_item_t *txt = txt_list; txt; txt = txt->next, i++) {
        txt_items[i].key = mdns_mem_strdup(txt->key);
        ESP_GOTO_ON_FALSE(txt_items[i].key, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate key");

        value_len[i] = txt->value_len;
        if (!txt->value) {
            ESP_GOTO_ON_FALSE(txt->value_len == 0, ESP_ERR_INVALID_ARG, cleanup, TAG, "Invalid value");
            continue;
        }

        txt_items[i].value = mdns_mem_calloc(txt->value_len + 1, sizeof(char));
        ESP_GOTO_ON_FALSE(txt_items[i].value, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate value");
        memcpy((char *)txt_items[i].value, txt->value, txt->value_len);
    }

    *out_value_len = value_len;
    *out_count = count;
    *out_txt = txt_items;
    return true;

error:
    HOOK_MALLOC_FAILED;
cleanup:
    for (size_t i = 0; i < count; i++) {
        mdns_mem_free((char *)txt_items[i].key);
        mdns_mem_free((char *)txt_items[i].value);
    }
    mdns_mem_free(value_len);
    mdns_mem_free(txt_items);
    return false;
}

static bool project_addr(const mdns_cache_addr_t *addr_list, mdns_cache_record_mask_t records,
                         mdns_ip_addr_t **out_addr_list)
{
    mdns_ip_addr_t *head = NULL;
    mdns_ip_addr_t **tail = &head;

    *out_addr_list = NULL;

    for (const mdns_cache_addr_t *addr = addr_list; addr; addr = addr->next) {
        if (!(records & get_addr_cache_record_type(&addr->addr))) {
            continue;
        }
        mdns_ip_addr_t *new_addr = mdns_mem_calloc(1, sizeof(mdns_ip_addr_t));
        if (!new_addr) {
            HOOK_MALLOC_FAILED;
            while (head) {
                mdns_ip_addr_t *next = head->next;
                mdns_mem_free(head);
                head = next;
            }
            return false;
        }
        new_addr->addr = addr->addr;
        new_addr->ttl = addr->ttl;
        *tail = new_addr;
        tail = &new_addr->next;
    }

    *out_addr_list = head;
    return true;
}

esp_err_t mdns_priv_cache_to_result(const mdns_cache_entry_t *entry, const mdns_service_cache_t *service,
                                    const mdns_cache_subtype_t *subtype, mdns_cache_record_mask_t projection_records,
                                    mdns_cache_record_mask_t removed_records, mdns_result_t **out_result)
{
    if (!out_result) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_result = NULL;
    if (!entry || (!service && (projection_records & (MDNS_CACHE_RECORD_PTR | MDNS_CACHE_RECORD_SUBTYPE
                                                      | MDNS_CACHE_RECORD_SRV | MDNS_CACHE_RECORD_TXT)))
            || ((projection_records & MDNS_CACHE_RECORD_SUBTYPE) && !subtype)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t ret = ESP_OK;
    mdns_result_t *result = mdns_mem_calloc(1, sizeof(mdns_result_t));
    ESP_GOTO_ON_FALSE(result, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate result");

    result->esp_netif = entry->esp_netif;
    result->ip_protocol = entry->ip_protocol;

    if (service && (projection_records & MDNS_CACHE_RECORD_PTR)) {
        result->ttl = (removed_records & MDNS_CACHE_RECORD_PTR) ? 0 : service->ptr_ttl;
    } else if (projection_records & MDNS_CACHE_RECORD_SUBTYPE) {
        result->ttl = (removed_records & MDNS_CACHE_RECORD_SUBTYPE) ? 0 : subtype->ttl;
        if (!mdns_utils_str_null_or_empty(subtype->subtype)) {
            result->subtype = mdns_mem_strdup(subtype->subtype);
            ESP_GOTO_ON_FALSE(result->subtype, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate subtype");
        }
    }

    if (projection_records & (MDNS_CACHE_RECORD_PTR | MDNS_CACHE_RECORD_SUBTYPE | MDNS_CACHE_RECORD_SRV | MDNS_CACHE_RECORD_TXT)) {
        if (!mdns_utils_str_null_or_empty(service->instance_name)) {
            result->instance_name = mdns_mem_strdup(service->instance_name);
            ESP_GOTO_ON_FALSE(result->instance_name, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate instance name");
        }
        if (!mdns_utils_str_null_or_empty(service->service)) {
            result->service_type = mdns_mem_strdup(service->service);
            ESP_GOTO_ON_FALSE(result->service_type, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate service type");
        }
        if (!mdns_utils_str_null_or_empty(service->proto)) {
            result->proto = mdns_mem_strdup(service->proto);
            ESP_GOTO_ON_FALSE(result->proto, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate protocol");
        }
    }

    bool project_srv = (projection_records & MDNS_CACHE_RECORD_SRV) && service && service->srv_present;
    if ((project_srv || (!service && (projection_records & MDNS_CACHE_RECORD_ADDR))) && entry->hostname) {
        result->hostname = mdns_mem_strdup(entry->hostname);
        ESP_GOTO_ON_FALSE(result->hostname, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate hostname");
    }
    if (project_srv) {
        result->port = service->port;
        result->priority = service->priority;
        result->weight = service->weight;
        result->srv_ttl = (removed_records & MDNS_CACHE_RECORD_SRV) ? 0 : service->srv_ttl;
    }

    if ((projection_records & MDNS_CACHE_RECORD_TXT) && service && service->txt_present) {
        ESP_GOTO_ON_FALSE(project_txt(service->txt_list, &result->txt, &result->txt_value_len, &result->txt_count),
                          ESP_ERR_NO_MEM, error, TAG, "Failed to project TXT");
        result->txt_ttl = (removed_records & MDNS_CACHE_RECORD_TXT) ? 0 : service->txt_ttl;
    }

    if ((projection_records & MDNS_CACHE_RECORD_ADDR) && (!(projection_records & MDNS_CACHE_RECORD_SRV) || project_srv)) {
        ESP_GOTO_ON_FALSE(project_addr(entry->addr_list, projection_records, &result->addr), ESP_ERR_NO_MEM, error, TAG,
                          "Failed to project address list");
    }

    *out_result = result;
    return ret;

error:
    HOOK_MALLOC_FAILED;
    mdns_priv_query_results_free(result);
    return ret;
}

void mdns_priv_cache_process_sync(void)
{
    if (!s_sync_pending) {
        return;
    }
    s_sync_pending = false;

    mdns_cache_entry_t *entry = s_cache;
    while (entry) {
        mdns_cache_entry_t *next_entry = entry->next;

        mdns_cache_record_mask_t addr_records = entry->addr_sync_records;
        if (addr_records != MDNS_CACHE_RECORD_INVALID) {
            if (!mdns_priv_browse_update_from_cache(entry, NULL, addr_records)) {
                ESP_LOGW(TAG, "Failed to notify address browse, dropping sync mark");
            }
            entry->addr_sync_records = MDNS_CACHE_RECORD_INVALID;
        }

        for (mdns_service_cache_t *service = entry->service_cache_list; service; service = service->next) {
            mdns_cache_record_mask_t records = service->sync_records;
            if (records == MDNS_CACHE_RECORD_INVALID) {
                continue;
            }
            if (!mdns_priv_browse_update_from_cache(entry, service, records)) {
                ESP_LOGW(TAG, "Failed to notify browse, dropping sync mark");
            }
            service_cache_clear_sync_out(service);
        }

        if (addr_records != MDNS_CACHE_RECORD_INVALID) {
            cache_remove_entry_if_empty(entry);
        }
        entry = next_entry;
    }
}

esp_err_t mdns_priv_cache_notify_browse(mdns_browse_t *browse, const mdns_browse_handler_list_t *notifier)
{
    if (!browse || !notifier) {
        return ESP_ERR_INVALID_ARG;
    }

    bool notified = true;
    const bool address_browse = browse->type == MDNS_BROWSE_TYPE_RECORD_A || browse->type == MDNS_BROWSE_TYPE_RECORD_AAAA;

    for (mdns_cache_entry_t *entry = s_cache; entry; entry = entry->next) {
        if (address_browse) {
            esp_err_t ret = mdns_priv_browse_notify_from_cache(entry, NULL, browse, notifier);
            notified &= (ret == ESP_OK || ret == ESP_ERR_NOT_FOUND);
            continue;
        }
        for (mdns_service_cache_t *service = entry->service_cache_list; service; service = service->next) {
            esp_err_t ret = mdns_priv_browse_notify_from_cache(entry, service, browse, notifier);
            notified &= (ret == ESP_OK || ret == ESP_ERR_NOT_FOUND);
        }
    }

    return notified ? ESP_OK : ESP_FAIL;
}
