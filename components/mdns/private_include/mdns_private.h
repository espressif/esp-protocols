/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "sdkconfig.h"
#include "mdns.h"
#include "esp_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_system.h"

/** Number of predefined interfaces */
#ifndef CONFIG_MDNS_PREDEF_NETIF_STA
#define CONFIG_MDNS_PREDEF_NETIF_STA 0
#endif
#ifndef CONFIG_MDNS_PREDEF_NETIF_AP
#define CONFIG_MDNS_PREDEF_NETIF_AP 0
#endif
#ifndef CONFIG_MDNS_PREDEF_NETIF_ETH
#define CONFIG_MDNS_PREDEF_NETIF_ETH 0
#endif
#define MDNS_MAX_PREDEF_INTERFACES (CONFIG_MDNS_PREDEF_NETIF_STA + CONFIG_MDNS_PREDEF_NETIF_AP + CONFIG_MDNS_PREDEF_NETIF_ETH)

#ifdef CONFIG_LWIP_IPV6_NUM_ADDRESSES
#define NETIF_IPV6_MAX_NUMS CONFIG_LWIP_IPV6_NUM_ADDRESSES
#else
#define NETIF_IPV6_MAX_NUMS 3
#endif

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 1, 0)
/* CONFIG_LWIP_IPV4 was introduced in IDF v5.1 */
/* For IDF v5.0, set CONFIG_LWIP_IPV4 to 1 by default */
#ifndef CONFIG_LWIP_IPV4
#define CONFIG_LWIP_IPV4 1
#endif // CONFIG_LWIP_IPV4
#endif // ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 1, 0)

/** Number of configured interfaces */
#if MDNS_MAX_PREDEF_INTERFACES > CONFIG_MDNS_MAX_INTERFACES
#warning Number of configured interfaces is less then number of predefined interfaces. Please update CONFIG_MDNS_MAX_INTERFACES.
#define MDNS_MAX_INTERFACES (MDNS_MAX_PREDEF_INTERFACES)
#else
#define MDNS_MAX_INTERFACES (CONFIG_MDNS_MAX_INTERFACES)
#endif

/** The maximum number of services */
#define MDNS_MAX_SERVICES           CONFIG_MDNS_MAX_SERVICES

#define MDNS_ANSWER_PTR_TTL         4500
#define MDNS_ANSWER_TXT_TTL         4500
#define MDNS_ANSWER_SRV_TTL         120
#define MDNS_ANSWER_A_TTL           120
#define MDNS_ANSWER_AAAA_TTL        120

#define MDNS_FLAGS_QUERY_REPSONSE   0x8000
#define MDNS_FLAGS_AUTHORITATIVE    0x0400
#define MDNS_FLAGS_QR_AUTHORITATIVE (MDNS_FLAGS_QUERY_REPSONSE | MDNS_FLAGS_AUTHORITATIVE)
#define MDNS_FLAGS_DISTRIBUTED      0x0200

#define MDNS_NAME_REF               0xC000

//custom type! only used by this implementation
//to help manage service discovery handling
#define MDNS_TYPE_SDPTR             0x0032

#define MDNS_CLASS_IN               0x0001
#define MDNS_CLASS_ANY              0x00FF
#define MDNS_CLASS_IN_FLUSH_CACHE   0x8001

#define MDNS_ANSWER_ALL             0x3F
#define MDNS_ANSWER_PTR             0x08
#define MDNS_ANSWER_TXT             0x04
#define MDNS_ANSWER_SRV             0x02
#define MDNS_ANSWER_A               0x01
#define MDNS_ANSWER_AAAA            0x10
#define MDNS_ANSWER_NSEC            0x20
#define MDNS_ANSWER_SDPTR           0x80
#define MDNS_ANSWER_AAAA_SIZE       16

#define MDNS_SERVICE_PORT           5353                    // UDP port that the server runs on
#define MDNS_SERVICE_ADD_TIMEOUT_MS CONFIG_MDNS_SERVICE_ADD_TIMEOUT_MS

#define MDNS_PACKET_QUEUE_LEN       16                      // Maximum packets that can be queued for parsing
#define MDNS_ACTION_QUEUE_LEN       CONFIG_MDNS_ACTION_QUEUE_LEN  // Maximum actions pending to the server
#define MDNS_TXT_MAX_LEN            1024                    // Maximum string length of text data in TXT record
#define MDNS_MAX_PACKET_SIZE        1460                    // Maximum size of mDNS  outgoing packet

#define MDNS_HEAD_LEN               12
#define MDNS_HEAD_ID_OFFSET         0
#define MDNS_HEAD_FLAGS_OFFSET      2
#define MDNS_HEAD_QUESTIONS_OFFSET  4
#define MDNS_HEAD_ANSWERS_OFFSET    6
#define MDNS_HEAD_SERVERS_OFFSET    8
#define MDNS_HEAD_ADDITIONAL_OFFSET 10

#define MDNS_TYPE_OFFSET            0
#define MDNS_CLASS_OFFSET           2
#define MDNS_TTL_OFFSET             4
#define MDNS_LEN_OFFSET             8
#define MDNS_DATA_OFFSET            10

#define MDNS_SRV_PRIORITY_OFFSET    0
#define MDNS_SRV_WEIGHT_OFFSET      2
#define MDNS_SRV_PORT_OFFSET        4
#define MDNS_SRV_FQDN_OFFSET        6

#define MDNS_TIMER_PERIOD_US        (CONFIG_MDNS_TIMER_PERIOD_MS*1000)

#define MDNS_US_PER_SEC             1000000LL
#define MDNS_PERCENTAGE             100
#define MDNS_DNS_LABEL_LEN_SIZE     1                       // 1-byte length prefix per DNS label
#define MDNS_DNS_ROOT_LABEL_SIZE    1                       // 1-byte null terminator at end of FQDN
#define MDNS_QUESTION_FOOTER_SIZE   4                       // QTYPE (2 bytes) + QCLASS (2 bytes)

#define queueToEnd(type, queue, item)       \
    if (!queue) {                           \
        queue = item;                       \
    } else {                                \
        type * _q = queue;                  \
        while (_q->next) { _q = _q->next; } \
        _q->next = item;                    \
    }

#define queueDetach(type, queue, item)              \
    if (queue) {                                    \
        if (queue == item) {                        \
            queue = queue->next;                    \
        } else {                                    \
            type * _q = queue;                      \
            while (_q->next && _q->next != item) {  \
                _q = _q->next;                      \
            }                                       \
            if (_q->next == item) {                 \
                _q->next = item->next;              \
                item->next = NULL;                  \
            }                                       \
        }                                           \
    }

#define queueFree(type, queue)  while (queue) { type * _q = queue; queue = queue->next; mdns_mem_free(_q); }

#ifndef HOOK_MALLOC_FAILED
#define HOOK_MALLOC_FAILED  do { ESP_LOGE(TAG, "Cannot allocate memory (%s(%d), free heap: %" PRIu32 " bytes)", __func__, __LINE__, esp_get_free_heap_size()); } while(0)
#endif

typedef size_t mdns_if_t;

typedef enum {
    MDNS_ANSWER, MDNS_NS, MDNS_EXTRA
} mdns_parsed_record_type_t;

typedef enum {
    ACTION_SYSTEM_EVENT,
    ACTION_HOSTNAME_SET,
    ACTION_INSTANCE_SET,
    ACTION_SEARCH_ADD,
    ACTION_SEARCH_SEND,
    ACTION_SEARCH_END,
    ACTION_BROWSE_START,
    ACTION_BROWSE_END,
    ACTION_TX_HANDLE,
    ACTION_RX_HANDLE,
    ACTION_TASK_STOP,
    ACTION_DELEGATE_HOSTNAME_ADD,
    ACTION_DELEGATE_HOSTNAME_REMOVE,
    ACTION_DELEGATE_HOSTNAME_SET_ADDR,
    ACTION_BROWSE_SEND_BY_IP_PROTOCOL,
    ACTION_MAX
} mdns_action_type_t;

typedef enum {
    ACTION_RUN,
    ACTION_CLEANUP,
} mdns_action_subtype_t;

typedef struct {
    uint16_t id;
    uint16_t flags;
    uint16_t questions; //QDCOUNT
    uint16_t answers;   //ANCOUNT
    uint16_t servers;   //NSCOUNT
    uint16_t additional;//ARCOUNT
} mdns_header_t;

typedef struct {
    char host[MDNS_NAME_BUF_LEN]; // hostname for A/AAAA records, instance name for SRV records
    char service[MDNS_NAME_BUF_LEN];
    char proto[MDNS_NAME_BUF_LEN];
    char domain[MDNS_NAME_BUF_LEN];
    uint8_t parts;
    uint8_t sub; // 0: no subtype, 1: subtype
    bool    invalid;
} mdns_name_t;

typedef struct mdns_parsed_question_s {
    struct mdns_parsed_question_s *next;
    uint16_t type;
    bool sub;
    bool unicast;
    char *host;
    char *service;
    char *proto;
    char *domain;
} mdns_parsed_question_t;

typedef struct mdns_parsed_record_s {
    struct mdns_parsed_record_s *next;
    mdns_parsed_record_type_t record_type;
    uint16_t type;
    uint16_t clas;
    uint8_t flush;
    uint32_t ttl;
    char *host;
    char *service;
    char *proto;
    char *domain;
    uint16_t data_len;
    uint8_t *data;
} mdns_parsed_record_t;

typedef struct {
    mdns_if_t tcpip_if;
    mdns_ip_protocol_t ip_protocol;
    esp_ip_addr_t src;
    uint16_t src_port;
    uint8_t multicast;
    uint8_t authoritative;
    uint8_t probe;
    uint8_t discovery;
    uint8_t distributed;
    mdns_parsed_question_t *questions;
    mdns_parsed_record_t *records;
    uint16_t id;
} mdns_parsed_packet_t;

typedef struct {
    mdns_if_t tcpip_if;
    mdns_ip_protocol_t ip_protocol;
    struct pbuf *pb;
    esp_ip_addr_t src;
    esp_ip_addr_t dest;
    uint16_t src_port;
    uint8_t multicast;
} mdns_rx_packet_t;

typedef struct mdns_txt_linked_item_s {
    const char *key;                        /*!< item key name */
    char *value;                            /*!< item value string */
    uint8_t value_len;                      /*!< item value length */
    struct mdns_txt_linked_item_s *next;    /*!< next result, or NULL for the last result in the list */
} mdns_txt_linked_item_t;

typedef struct mdns_subtype_s {
    const char *subtype;                    /*!< subtype */
    struct mdns_subtype_s *next;            /*!< next result, or NULL for the last result in the list */
} mdns_subtype_t;

typedef struct {
    const char *instance;
    const char *service;
    const char *proto;
    const char *hostname;
    uint16_t priority;
    uint16_t weight;
    uint16_t port;
    mdns_txt_linked_item_t *txt;
    mdns_subtype_t *subtype;
} mdns_service_t;

typedef struct mdns_srv_item_s {
    struct mdns_srv_item_s *next;
    mdns_service_t *service;
} mdns_srv_item_t;

typedef struct mdns_out_question_s {
    struct mdns_out_question_s *next;
    uint16_t type;
    bool unicast;
    const char *host;
    const char *service;
    const char *proto;
    const char *domain;
    const char *subtype;
    bool own_dynamic_memory;
} mdns_out_question_t;

typedef struct mdns_host_item_t {
    const char *hostname;
    mdns_ip_addr_t *address_list;
    struct mdns_host_item_t *next;
} mdns_host_item_t;

typedef struct mdns_out_answer_s {
    struct mdns_out_answer_s *next;
    uint16_t type;
    uint8_t bye;
    uint8_t flush;
    mdns_service_t *service;
    mdns_host_item_t *host;
    const char *custom_instance;
    const char *custom_service;
    const char *custom_proto;
    const char *custom_subtype;
    uint32_t known_ttl;  /*!< remaining TTL for a cached answer */
} mdns_out_answer_t;

typedef struct mdns_tx_packet_s {
    struct mdns_tx_packet_s *next;
    uint32_t send_at;
    mdns_if_t tcpip_if;
    mdns_ip_protocol_t ip_protocol;
    esp_ip_addr_t dst;
    uint16_t port;
    uint16_t flags;
    uint8_t distributed;
    mdns_out_question_t *questions;
    mdns_out_answer_t *answers;
    mdns_out_answer_t *known_answers;  /*!< browse answers borrowing names from the cache during dispatch */
    mdns_out_answer_t *servers;
    mdns_out_answer_t *additional;
    bool queued;
    uint16_t id;
} mdns_tx_packet_t;

typedef enum {
    SEARCH_OFF,
    SEARCH_INIT,
    SEARCH_RUNNING,
    SEARCH_MAX
} mdns_search_once_state_t;

typedef enum {
    BROWSE_OFF,
    BROWSE_INIT,
    BROWSE_RUNNING,
    BROWSE_MAX
} mdns_browse_state_t;

typedef struct mdns_search_once_s {
    struct mdns_search_once_s *next;

    mdns_search_once_state_t state;
    uint32_t started_at;
    uint32_t sent_at;
    uint32_t timeout;
    mdns_query_notify_t notifier;
    SemaphoreHandle_t done_semaphore;
    uint16_t type;
    bool unicast;
    bool use_cached_known_answers;
    uint8_t max_results;
    uint8_t num_results;
    char *instance;
    char *service;
    char *proto;
    char *subtype;
    mdns_result_t *result;
} mdns_search_once_t;

/*
 * @brief mDNS browse types enum
 */
typedef enum {
    MDNS_BROWSE_TYPE_SERVICE, /* service browse */
    MDNS_BROWSE_TYPE_RECORD_PTR, /* PTR record browse */
    MDNS_BROWSE_TYPE_RECORD_SRV, /* SRV record browse */
    MDNS_BROWSE_TYPE_RECORD_TXT, /* TXT record browse */
    MDNS_BROWSE_TYPE_RECORD_A, /* A record browse */
    MDNS_BROWSE_TYPE_RECORD_AAAA, /* AAAA record browse */
} mdns_browse_type_t;

typedef struct mdns_browse_handler_list_s {
    struct mdns_browse_handler_list_s *next;
    mdns_browse_handler_t handler;
    void *context; /*!< User provided context pointer, mDNS component must not modify */
    mdns_browse_state_t state;
} mdns_browse_handler_list_t;

typedef struct mdns_browse_retry_s {
    int64_t due_us;  /*!< zero when not scheduled to send query */
    uint8_t rounds;
} mdns_browse_retry_t;

typedef struct mdns_browse_s {
    struct mdns_browse_s *next;

    mdns_browse_type_t type;
    mdns_browse_state_t state;
    mdns_browse_handler_list_t *handlers;
    mdns_browse_retry_t retry_items[MDNS_MAX_INTERFACES][MDNS_IP_PROTOCOL_MAX];

    char *instance; /*!< Instance name, or hostname for A/AAAA record browses. */
    char *service;
    char *proto;
    char *subtype;
} mdns_browse_t;

typedef struct {
    mdns_action_type_t type;
    union {
        struct {
            char *hostname;
        } hostname_set;
        char *instance;
        struct {
            mdns_if_t interface;
            mdns_event_actions_t event_action;
        } sys_event;
        struct {
            mdns_search_once_t *search;
        } search_add;
        struct {
            mdns_tx_packet_t *packet;
        } tx_handle;
        struct {
            mdns_rx_packet_t *packet;
        } rx_handle;
        struct {
            const char *hostname;
            mdns_ip_addr_t *address_list;
        } delegate_hostname;
        struct {
            mdns_browse_t *browse;
            mdns_browse_handler_list_t *handler_item;
        } browse_add;
        struct {
            mdns_if_t interface;
            mdns_ip_protocol_t ip_protocol;
        } browse_send;
    } data;
} mdns_action_t;

typedef enum {
    MDNS_CACHE_RECORD_INVALID       = 0,
    // PTR update flags
    MDNS_CACHE_RECORD_PTR           = (1U << 0), /*!< Normal PTR record updated, only notify no-subtype browses. */
    MDNS_CACHE_RECORD_SUBTYPE       = (1U << 1), /*!< PTR record with subtype updated, only notify browse with identical subtype. */
    // Other record update flags
    MDNS_CACHE_RECORD_SRV           = (1U << 2),
    MDNS_CACHE_RECORD_TXT           = (1U << 3),
    MDNS_CACHE_RECORD_A             = (1U << 4),
    MDNS_CACHE_RECORD_AAAA          = (1U << 5),
    MDNS_CACHE_RECORD_ADDR          = MDNS_CACHE_RECORD_A | MDNS_CACHE_RECORD_AAAA,
} mdns_cache_record_type_t;

typedef uint8_t mdns_cache_record_mask_t;

typedef enum {
    MDNS_CACHE_REFRESH_80_PERCENT,
    MDNS_CACHE_REFRESH_85_PERCENT,
    MDNS_CACHE_REFRESH_90_PERCENT,
    MDNS_CACHE_REFRESH_95_PERCENT,
    MDNS_CACHE_REFRESH_EXPIRE,
} mdns_cache_refresh_stage_t;

typedef uint8_t mdns_cache_refresh_state_t;

/**
 * @brief   mDNS cache expiry structure
 */
typedef struct mdns_cache_expiry_s {
    bool queued;
    mdns_cache_record_mask_t record_mask;
    mdns_cache_refresh_state_t refresh_state;
    struct mdns_cache_expiry_s *next;

    struct mdns_cache_entry_s *entry;
    struct mdns_service_cache_s *service;
    struct mdns_cache_addr_s *addr;
    struct mdns_cache_subtype_s *subtype;
    int64_t last_updated_at_us;  /*!< record last update time in microseconds */
    int64_t next_action_us; /*!< next refresh or expiration time in microseconds */
} mdns_cache_expiry_t;

/**
 * @brief   mDNS cache PTR subtype structure
 */
typedef struct mdns_cache_subtype_s {
    char *subtype;
    uint32_t ttl;
    bool pending_sync; /*!< true if the subtype needs sync notification */
    struct mdns_cache_subtype_s *next;
} mdns_cache_subtype_t;

/**
 * @brief   mDNS cache ADDR list structure
 */
typedef struct mdns_cache_addr_s {
    esp_ip_addr_t addr;
    uint32_t ttl;
    struct mdns_cache_addr_s *next;
} mdns_cache_addr_t;

/**
 * @brief   mDNS cache service structure, contains PTR (with subtype list), SRV and TXT records
 */
typedef struct mdns_service_cache_s {
    char *instance_name;
    char *service;
    char *proto;
    // PTR
    bool ptr_present;   /*!< true if PTR record is present */
    uint32_t ptr_ttl;
    // Subtype list
    mdns_cache_subtype_t *subtype_list;
    // SRV
    bool srv_present;   /*!< true if SRV record is present */
    uint16_t priority;
    uint16_t weight;
    uint16_t port;
    uint32_t srv_ttl;
    // TXT
    bool txt_present;   /*!< true if TXT record is present */
    mdns_txt_linked_item_t *txt_list;
    uint32_t txt_ttl;
    // To-sync flags
    mdns_cache_record_mask_t sync_records;      /*!< bitmask of records to sync, see @ref mdns_cache_record_type_t */
    // Re-resolve state, used while the PTR is cached but SRV or addresses are missing
    mdns_cache_record_mask_t resolve_records;   /*!< records being queried, MDNS_CACHE_RECORD_INVALID if none */
    uint8_t resolve_attempts;   /*!< number of queries sent for `resolve_records` */
    int64_t resolve_due_us;     /*!< time of the next query in microseconds */
    struct mdns_service_cache_s *next;
} mdns_service_cache_t;

/**
 * @brief   mDNS cache entry structure, contains hostname, IP address list and service cache list
 */
typedef struct mdns_cache_entry_s {
    char *hostname;
    esp_netif_t *esp_netif;
    mdns_ip_protocol_t ip_protocol;

    mdns_cache_addr_t *addr_list;
    mdns_cache_record_mask_t addr_sync_records; /*!< Pending A/AAAA record browse updates. */
    mdns_service_cache_t *service_cache_list;
    struct mdns_cache_entry_s *next;
} mdns_cache_entry_t;

/**
 * @brief   mDNS cache update result structure
 */
typedef enum {
    MDNS_CACHE_NO_CHANGE,   /*!< no change to the cache */
    MDNS_CACHE_ADDED,       /*!< new cache entry or service cache appended */
    MDNS_CACHE_UPDATED,     /*!< existing service cache entry updated */
    MDNS_CACHE_REMOVED,     /*!< existing service cache entry removed */
    MDNS_CACHE_ERROR,       /*!< error occurred while updating the cache */
} mdns_cache_update_result_t;
