/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Prefer PSRAM for Mosquitto broker allocations when enabled. Queue buffers,
 * client contexts and packet data are not accessed from ISRs, so they are a
 * natural fit for external RAM on PSRAM-enabled targets.
 */
#include <string.h>
#include "sdkconfig.h"

#if CONFIG_MOSQ_ALLOC_PREFER_SPIRAM

#include "esp_heap_caps.h"

/* Trailing arguments for heap_caps_*_prefer(): number of caps sets, then PSRAM first, internal RAM as fallback */
#define MOSQ_PREFER_PSRAM 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT

void *__wrap_mosquitto__malloc(size_t size)
{
    return heap_caps_malloc_prefer(size, MOSQ_PREFER_PSRAM);
}

void *__wrap_mosquitto__calloc(size_t nmemb, size_t size)
{
    return heap_caps_calloc_prefer(nmemb, size, MOSQ_PREFER_PSRAM);
}

void *__wrap_mosquitto__realloc(void *ptr, size_t size)
{
    return heap_caps_realloc_prefer(ptr, size, MOSQ_PREFER_PSRAM);
}

char *__wrap_mosquitto__strdup(const char *s)
{
    size_t len = strlen(s) + 1;
    char *dup = __wrap_mosquitto__malloc(len);
    if (dup) {
        memcpy(dup, s, len);
    }
    return dup;
}

#endif /* CONFIG_MOSQ_ALLOC_PREFER_SPIRAM */
