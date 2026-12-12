/*
 * SPDX-FileCopyrightText: 2025 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string.h>
#include <arpa/inet.h>
#include "esp_random.h"
#include "esp_dns_utils.h"

/**
 * @brief Creates a DNS query packet in the provided buffer
 *
 * @param buffer Buffer to store the DNS query
 * @param buffer_size Size of the buffer
 * @param hostname Domain name to query
 * @param addrtype Type of address to query (A or AAAA)
 * @param id_o Pointer to store the generated query ID
 *
 * @return size_t Size of the created query packet, or -1 on error
 */
size_t esp_dns_create_query(uint8_t *buffer, size_t buffer_size, const char *hostname, int addrtype, uint16_t *id_o)
{
    /*
     * Sample DNS Query for example.com (Type A)
     * 0x00, 0x00,       // Transaction ID
     * 0x01, 0x00,       // Flags: Standard query
     * 0x00, 0x01,       // Questions: 1
     * 0x00, 0x00,       // Answer RRs: 0
     * 0x00, 0x00,       // Authority RRs: 0
     * 0x00, 0x00,       // Additional RRs: 0
     * 0x07, 'e', 'x', 'a', 'm', 'p', 'l', 'e', // QNAME: example.com
     * 0x03, 'c', 'o', 'm',
     * 0x00,             // End of QNAME
     * 0x00, 0x01,       // QTYPE: A (host address)
     * 0x00, 0x01        // QCLASS: IN (internet)
     */

    if (buffer == NULL || hostname == NULL || id_o == NULL || hostname[0] == '\0') {
        return (size_t) -1;
    }

    /* Minimum query size: 12-byte header + at least 1-byte root + 4-byte question */
    if (buffer_size < sizeof(dns_header_t) + 1 + sizeof(dns_question_t)) {
        return (size_t) -1;
    }

    memset(buffer, 0, buffer_size);

    /* Set header fields using an aligned stack struct and memcpy */
    *id_o = (uint16_t)(esp_random() & 0xFFFF); /* Return the id for response validation */
    dns_header_t header = {
        .id = htons(*id_o),        /* Random transaction ID */
        .flags = htons(0x0100),    /* Standard query with recursion */
        .qdcount = htons(1),       /* One question */
    };
    memcpy(buffer, &header, sizeof(header));

    /* Add the question name */
    uint8_t *qname = buffer + sizeof(dns_header_t);
    size_t qname_wire_len = 0;
    const char *dot = hostname;

    while (*dot) {
        size_t scan_len = strnlen(dot, DNS_MAX_LABEL_LENGTH + 1);
        const char *next_dot = memchr(dot, '.', scan_len);
        if (!next_dot) {
            next_dot = dot + scan_len;
        }
        size_t label_len = (size_t)(next_dot - dot);

        /* Validate label length (1..63 octets) and total wire name length (<= 255 octets including root 0) */
        if (label_len == 0 || label_len > DNS_MAX_LABEL_LENGTH) {
            return (size_t) -1;
        }
        if (qname_wire_len + 1 + label_len + 1 > DNS_MAX_WIRE_NAME_LENGTH) {
            return (size_t) -1;
        }

        /* Check for buffer overflow before writing: length byte + label + null terminator + question */
        if ((size_t)(qname - buffer) + 1 + label_len + 1 + sizeof(dns_question_t) > buffer_size) {
            return (size_t) -1;
        }

        *qname++ = (uint8_t)label_len;
        memcpy(qname, dot, label_len);
        qname += label_len;
        qname_wire_len += 1 + label_len;
        dot = (*next_dot) ? next_dot + 1 : next_dot;
    }

    /* Reject hostname that consisted only of '.' (no labels encoded) */
    if (qname_wire_len == 0) {
        return (size_t) -1;
    }

    *qname++ = 0;  /* Null-terminate the question name */

    /* Set question fields using memcpy to avoid unaligned 16-bit accesses */
    dns_question_t question = {
        .qtype = htons((uint16_t)addrtype),
        .qclass = htons(DNS_RRCLASS_IN),
    };
    memcpy(qname, &question, sizeof(question));
    qname += sizeof(question);

    /* Return the total query size */
    return (size_t)(qname - buffer);
}

/**
 * @brief Skips over a DNS name in a DNS reply message and returns the offset to the end of the name.
 *
 * This function handles both uncompressed labels and compression pointers according to RFC 1035.
 * Reference: RFC 1035, sections 3.1 (Name Space Definitions) and 4.1.4 (Message Compression).
 *
 * @param ptr Pointer to the start of the DNS name in the DNS message
 * @param remaining_bytes Number of bytes remaining in the buffer
 *
 * @return uint8_t* Pointer to the end of the DNS name, or NULL on error
 */
static uint8_t *skip_dns_name(uint8_t *ptr, size_t remaining_bytes)
{
    size_t offset = 0;

    /* Loop through each part of the name, handling labels and compression pointers */
    while (1) {
        if (offset >= remaining_bytes) {
            return NULL;
        }

        /* Check for end of name (0x00) */
        if (ptr[offset] == 0) {
            offset += 1;
            break;
        }

        /* Check if this part is a compression pointer, indicated by the two high bits set to 1 (0xC0) */
        /* RFC 1035, Section 4.1.4: Compression pointers */
        if ((ptr[offset] & 0xC0) == 0xC0) {
            /* Compression pointer is 2 bytes */
            if (remaining_bytes - offset < 2) {
                return NULL;
            }
            offset += 2;
            return ptr + offset; /* End of name processing due to pointer */
        } else {
            /* Otherwise, it's a label
               RFC 1035, Section 3.1: Labels
               - The first byte is the length of this label
               - Followed by 'length' bytes of label content */
            size_t label_len = ptr[offset];
            /* RFC 1035: top two bits of label length must be zero (max 63) */
            if (label_len > 63) {
                return NULL;
            }
            /* 1 byte for length + label_len for content; subtract to avoid overflow */
            if (label_len + 1 > remaining_bytes - offset) {
                return NULL;
            }
            offset += label_len + 1;
        }
    }

    return ptr + offset;
}

/**
 * @brief Parses a DNS response message
 *
 * @param buffer Buffer containing the DNS response
 * @param response_size Size of the response buffer
 *
 * @param dns_response Structure to store parsed response
 * @param max_ips Maximum number of IP addresses to collect (must be > 0)
 */
void esp_dns_parse_response(uint8_t *buffer, size_t response_size, dns_response_t *dns_response, u8_t max_ips)
{
    /* Validate input buffer and minimum size */
    assert(buffer != NULL);

    dns_response->status_code = ERR_OK; /* Initialize DNS response code */

    if (response_size < sizeof(dns_header_t)) {
        dns_response->status_code = ERR_VAL;
        return;
    }

    if (max_ips == 0) {
        dns_response->status_code = ERR_ARG;
        return;
    }

    uint8_t *buffer_end = buffer + response_size;

    dns_header_t header;
    memcpy(&header, buffer, sizeof(header));

    /* Check if there are answers and Transaction id matches */
    int answer_count = ntohs(header.ancount);
    if ((ntohs(header.id) != dns_response->id) || (answer_count == 0)) {
        dns_response->status_code = ERR_VAL; /* DNS response code */
        return;
    }

    /* Ensure we scan up to ESP_DNS_MAX_ANSWER_SCAN answers */
    dns_response->num_answers = 0;
    int scan_count = (answer_count < ESP_DNS_MAX_ANSWER_SCAN ? answer_count : ESP_DNS_MAX_ANSWER_SCAN);

    /* Skip the header and question section */
    uint8_t *ptr = buffer + sizeof(dns_header_t);

    /* Skip the question name */
    if (ptr > buffer_end) {
        dns_response->status_code = ERR_VAL;
        return;
    }
    ptr = skip_dns_name(ptr, buffer_end - ptr);
    if (ptr == NULL) {
        dns_response->status_code = ERR_VAL;
        return;
    }

    /* Skip the question type and class */
    if (ptr + sizeof(dns_question_t) > buffer_end) {
        dns_response->status_code = ERR_VAL;
        return;
    }
    ptr += sizeof(dns_question_t);

    /* Parse each answer record */
    for (int i = 0; i < scan_count; i++) {
        if (dns_response->num_answers >= max_ips) {
            break;
        }

        /* Answer fields */
        if (ptr > buffer_end) {
            dns_response->status_code = ERR_VAL;
            return;
        }
        ptr = skip_dns_name(ptr, buffer_end - ptr);
        if (ptr == NULL) {
            dns_response->status_code = ERR_VAL;
            return;
        }

        if (ptr + SIZEOF_DNS_ANSWER_FIXED > buffer_end) {
            dns_response->status_code = ERR_VAL;
            return;
        }

        /* Copy fixed RR fields into aligned locals. The wire pointer is not
         * guaranteed to be aligned, and dns_answer_t is larger than the 10-byte
         * wire record because of trailing padding. */
        uint16_t raw_type;
        uint16_t raw_class;
        uint32_t raw_ttl;
        uint16_t raw_data_len;
        memcpy(&raw_type, ptr, sizeof(raw_type));
        memcpy(&raw_class, ptr + 2, sizeof(raw_class));
        memcpy(&raw_ttl, ptr + 4, sizeof(raw_ttl));
        memcpy(&raw_data_len, ptr + 8, sizeof(raw_data_len));
        uint16_t type = ntohs(raw_type);
        uint16_t class = ntohs(raw_class);
        uint32_t ttl = ntohl(raw_ttl);
        uint16_t data_len = ntohs(raw_data_len);

        /* Skip fixed parts of answer (type, class, ttl, data_len) */
        ptr += SIZEOF_DNS_ANSWER_FIXED;

        if (ptr + data_len > buffer_end) {
            dns_response->status_code = ERR_VAL;
            return;
        }

        /* Validate RR class and ttl */
        if ((class != DNS_RRCLASS_IN) || (ttl > DNS_MAX_TTL)) {
            goto next_answer;
        }

        /* Check the type of answer */
        if (type == DNS_RRTYPE_A && data_len == 4) {
            /* IPv4 Address (A record) */
            memcpy(&dns_response->answers[dns_response->num_answers], ptr, sizeof(struct in_addr));
            IP_SET_TYPE(&dns_response->answers[dns_response->num_answers], IPADDR_TYPE_V4);
            dns_response->num_answers++;
        } else if (type == DNS_RRTYPE_AAAA && data_len == 16) {
            /* IPv6 Address (AAAA record) */
            memcpy(&dns_response->answers[dns_response->num_answers], ptr, sizeof(struct in6_addr));
            IP_SET_TYPE(&dns_response->answers[dns_response->num_answers], IPADDR_TYPE_V6);
            dns_response->num_answers++;
        }

next_answer:
        /* Move pointer to next answer */
        ptr += data_len;
    }
}

u8_t esp_dns_clamp_addr_cnt(u8_t addr_cnt)
{
    if (addr_cnt == 0) {
        return 0;
    }
    if (addr_cnt > MAX_ANSWERS) {
        return MAX_ANSWERS;
    }
    return addr_cnt;
}

/**
 * @brief Copies parsed IP addresses from a DNS response to an array.
 *
 * This function retrieves the valid IPv4 and IPv6 addresses that were
 * previously parsed and stored in the DNS response structure, copying
 * them into the provided array.
 *
 * @param response The parsed DNS response
 * @param ipaddr Array to store the copied IP addresses
 * @param max_entries Number of slots available in ipaddr (must be > 0)
 *
 * @return err_t ERR_OK on success, ERR_ARG if ipaddr is NULL or max_entries is 0,
 *         or an error code from the response
 */
err_t esp_dns_get_ips_from_response(const dns_response_t *response, ip_addr_t ipaddr[], u8_t max_entries)
{
    if (ipaddr == NULL || max_entries == 0) {
        return ERR_ARG;
    }

    memset(ipaddr, 0, max_entries * sizeof(ip_addr_t));

    if (response->status_code != ERR_OK) {
        return response->status_code;
    }

    if (response->num_answers == 0) {
        return ERR_VAL;
    }

    u8_t copy_count = (u8_t)response->num_answers;
    if (copy_count > max_entries) {
        copy_count = max_entries;
    }

    for (u8_t i = 0; i < copy_count; i++) {
        ipaddr[i] = response->answers[i];
    }

    return ERR_OK;
}
