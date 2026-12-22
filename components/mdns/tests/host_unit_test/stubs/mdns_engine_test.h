/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Select when the engine stub runs the system event actions
 *
 * With hold off (the default), the stub ignores them. With hold on, it keeps them, as the action queue
 * does, until mdns_test_engine_run_held(). Turning hold off drops the actions that are still held.
 */
void mdns_test_engine_hold_system_events(bool hold);

/**
 * @brief  Run the held system event actions in order, as the service task does
 *
 * The stub runs only the enable and disable actions.
 *
 * @return Number of actions taken from the queue
 */
size_t mdns_test_engine_run_held(void);

#ifdef __cplusplus
}
#endif
